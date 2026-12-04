# CardSynth — Development Plan

A barebones **monophonic** synthesizer for the M5Stack Cardputer ADV.
Spec: see `spec.md`. Scope locked: **no filter, no ADSR, no LFO; bitcrusher + octaver are the only FX.**

## Architecture decisions

- **Framework:** Arduino-ESP32 core 3.3.13 + M5Unified/M5GFX/M5Cardputer. Build loop fully established via `arduino-cli` (compile + flash verified).
- **Audio out:** one processing pipeline; the ADV's ES8311 codec feeds the internal speaker and the 3.5 mm jack. Line-out quality mirrors the speaker path (user-verified acceptable).
- **Sample rate:** 44.1 kHz, internal SRAM only.
- **Monophonic engine:** one note at a time — the user presses a single key (last-note priority; releasing the key releases the note). Piano-style key mapping retained for pitch range (whites bottom row, sharps middle row, arrows shift octave).
- **3 oscillators per note**, running simultaneously; each pitched −36/+36 semitones relative to the played note (chords/intervals from a single key). Each oscillator's offset can be **sequenced per step** (16 steps × 3 offsets).
- **Octaver FX:** adds +1 and/or +2 octave copies of the current voice (upward only per spec).
- **Bitcrusher:** bit-depth + sample-hold, post voice-sum.
- **Glide (portamento):** mono, exponential slew from previous pitch.
- **De-click:** fixed 2 ms attack / 10 ms release ramps on the voice gate (the "no ADSR" compromise).
- **Sequencer:** 16 steps, step resolutions 1/1 … 1/16 (default 1/16). Each step stores the 3 per-osc semitone offsets. The played key provides the root; the sequencer walks the oscillator offsets on top of it. **Open question (default chosen):** when no key is held, the pattern needs a root — default is a per-pattern root note, editable; a held key overrides it live.
- **Persistence:** 10 pattern slots (48 bytes of step data + meta each) in NVS; song chains of up to 4 patterns, loop option.
- **MIDI sync (final phase):** incoming only — USB host, MIDI clock + start/stop from a Roland T-8/S-1. Internal clock otherwise.
- **User-editable:** tempo, osc type, glide time, per-osc offsets (live + sequenced), bitcrusher amount, octaver mode. Pages: SEQ / PATCH / FX / SONG.

## Risk register

| Risk | Severity | Mitigation |
|---|---|---|
| Keyboard input death under key bursts (TCA8418 FIFO overflow in M5Cardputer lib + INT-line storm) | Medium — **defused by the mono design** (single-key play cannot mash) | Root cause diagnosed & patched (see `PATCHES.md`); ISR-storm auto-recovery + core-0 watchdog with NVS dump remain as permanent safety nets |
| USB MIDI host enumeration with Roland (OTG role, VBUS) | High, deferred | Final-phase spike (`spike/usb_host_spike/` sketch ready). Fallbacks: Roland on battery, Grove USB-host adapter, internal-clock-only v1 |
| UI density on 135×240 (16 steps × 3 osc offsets) | Low | Page-based UI: osc select, step select, offset edit via keys; step grid 8 px/step |
| Sequencer root note ambiguity (no key held) | Low | Default: per-pattern root, live key overrides |

## Phases

### Phase 0 — Bring-up ✅
- [x] Toolchain: Arduino-ESP32 + M5Unified/M5GFX/M5Cardputer, build + flash loop (incl. workarounds for Cloudflare-blocked arduino.cc; see PATCHES.md)
- [x] Display (native 240×135 rotation 0), keyboard, speaker verified on the ADV
- [x] 3.5 mm jack listen test — acceptable, shares the ES8311 codec path
- Deliverable: hardware validated

### Phase 1 — Audio core ✅
- [x] FreeRTOS render task (core 1, prio 5), 3× rotating 256-frame buffers streamed via M5Unified `playRaw` + release callback
- [x] Headroom measured at 44.1 kHz: one sinf/sample voice = **4.1% load (max 4.7%), 0 underruns**
- Deliverable: stable audio pipeline — done

### Phase 2 — Mono synth engine (rework; ~3–4 days) ✅
- [x] PolyBLEP square / saw / pulse oscillators (built in the poly phase, reused)
- [x] De-click ramps, glide, last-note-priority mono voice (rework from 6-voice poly)
- [x] 3-oscillator voice: per-osc semitone offset −36/+36, static offsets editable live
- [x] Patch page UI: osc select (1/2/3), offset edit, osc type, glide
- [x] Keyboard-as-piano live input (single key at a time)
- [x] Freeze safety nets: TCA8418 FIFO patch, ISR-storm auto-recovery, core-0 watchdog (NVS dump + boot replay)
- Deliverable: playable mono synth — one key produces a 3-osc chord

### Phase 3 — Sequencer (~1 week) ✅
- [x] Internal clock with tempo control (clock source designed swappable)
- [x] 16 steps × 3 per-osc offsets; step resolutions 1/1 … 1/16 (default 1/16)
- [x] Step edit UI (select step, select osc, edit offset); per-pattern root note
- [x] Pattern select, play/stop; sequencer walks osc offsets over the held/root note
- Deliverable: standalone groovebox

### Phase 4 — FX: bitcrusher + octaver (2–3 days) ✅
- [x] Bitcrusher: bit depth + sample-hold, post voice-sum
- [x] Octaver: +1 / +2 octave copies of the voice (off / +1 / +2 / both)
- [x] FX page: crusher amount, octaver mode
- Deliverable: full signal chain

### Phase 5 — Persistence + song mode (~4 days) ✅
- [x] 10 pattern slots in NVS (16 steps × 3 int8 offsets + meta each)
- [x] Song chain of up to 4 patterns, loop mode
- Deliverable: everything except MIDI is feature-complete

### Phase 6 — Polish (3–5 days)
- [ ] Gain staging — done in Phase 8 (per-osc octaver, peak sum capped ~1.0)
- [ ] Tuning table accuracy
- [ ] Pop-free transitions, sequencer boundary clicks
- [ ] Battery drain check

### Phase 7 — MIDI sync integration (final stage) — ON HOLD 2026-12-01
**Paused per todo.md: hardware block; development resumes once the required
hardware (Roland T-8/S-1) has been purchased.** The firmware work below is
implemented and PC-unit-tested (`tools\test-usbmidi.ps1`); only the on-device
link test remains.
Approach ported from the proven RG-808 USB-MIDI reader (raw class-driver on
the host stack, not TinyUSB's `tuh_midi` — its `midih_open` only claims
class 0x01 interfaces, while the Roland T-8/S-1 present the MIDI streaming
interface as vendor class 0xFF/subclass 0x03, confirmed in RG-808 probe logs).
- [ ] `usb_midi` module: IDF `usb_host` client (raw, port of RG-808 `usbmidi.c`
      + `midi.c` semantics): scan config descriptor for MIDI streaming
      (subclass 0x03), claim interface + alt setting, prefer bulk IN over
      interrupt (T-8: alt 0 bulk / alt 1 interrupt), drain the IN endpoint
      from the moment of enumeration (a master whose IN pipe nobody drains
      fills its buffer and gives up — confirmed on the T-8), expand 4-byte
      USB-MIDI event packets, feed a MIDI byte parser (running status, sysex,
      realtime interleave, SPP), measure tempo (24 clocks/quarter, smoothed),
      queue transport events (CLOCK/START/STOP/CONTINUE) to the render task.
- [ ] Sequencer external clock: steps fire per `96/scaleDen` clocks after the
      master's first clock post-START; STOP stops; SPP+CONTINUE re-positions
      (pattern: spp/step16ths mod 16; song: jump into the chain); auto
      fallback to internal clock on detach; SPACE joins a running master on
      the next step boundary; displayed tempo is borrowed from the master
      while synced.
- [ ] Host-side unit tests (pure parts: parser, packet expansion, endpoint
      pick policy) via `tools/test-usbmidi.ps1` (g++, mirrors RG-808
      `--test-usbmidi` / `--test-midi`).
- [ ] Build config: `USBMode=hwcdc` + `CDCOnBoot=Disabled` (OTG host claims
      the internal PHY; USB-Serial-JTAG dies at runtime, so diagnostics go to
      the LCD; host mode arms 5 s after boot or on any key, keeping the flash
      window open).
- Deliverable: syncs with T-8/S-1 (MIDI IN only per spec; master needs its
  own power — the S3 cannot supply VBUS)

### Phase 8 — Octaver rework: per-oscillator, +1 only (fold with Phase 6 gain staging)
Spec change (todo.md, 2026-12-01): the octaver copies **all three oscillators**
one octave up (C4+E4+G4 → also C5+E5+G5), and the **+2 mode is removed**.
- [x] Engine: octaver mode becomes 0 off / 1 on (+1). Voice layers become
      per-oscillator: `layer_phase/inc/target[kOscCount][1]`; each layer
      follows `note + offset[osc] + 12` (clamped 0..127) and renders with its
      own osc's waveform/duty (no more osc-1 waveform for all layers).
      Late-joining layers keep the snap-to-pitch behavior; glide slews all
      layers. A `dt > 0` guard keeps a just-enabled zero-increment layer out
      of polyBLEP.
- [x] Gain staging (with Phase 6): worst case 6 active oscillators (3 oscs +
      3 octaver layers). Octaver-off keeps the verified 0.20/os gain (peak
      0.6); octaver-on switches to 1/6 per osc so the peak sum stays ~1.0 in
      every mode. Final ±1 clamp retained as a safety.
- [x] FX page: octaver cycles off/on (+1 all); PLAY info chip shows OCT+1.
- [x] Persistence: `SavedConfig.octaver` values 0/1; old saves with value 2/3
      clamp to 1. `kCfgMagic` stays until Phase 11 changes the song layout.
- [ ] CPU check: 6 polyBLEP oscs at 44.1 kHz — expected well under 10% of
      core 1 (was ~5% for 5 oscs); confirm via the heartbeat load figures
      **on device** (compile verified; sketch 46% flash / 9% RAM).
- Deliverable: octaver thickens the whole 3-osc chord, CPU + gain verified.

### Phase 9 — Pattern editor quick wins
- [x] SEQ page: display **SAVED** in the header for 2 s after `w`, same
      behavior as the SONG page (`s_saved_at` already exists). The label now
      clears itself after the 2 s (one forced redraw) — this also fixes the
      SONG page's SAVED lingering until the next keypress.
- [x] SEQ page: linked step edit — key `a` toggles **ALL** editing (same delta
      applied to all 3 oscillators at the cursor step, rests unchanged).
      `ALL` indicator in the SEQ header when active. Added
      `seq_set_step_offset_all()` in the sequencer. Shifted D-pad variants
      (`: > < ?`) now also register, so shift+plain-key works.
- [x] SEQ page: root octave −1/0/+1 — **shift + , / .** (left/right) adds
      ±12 to the pattern root (clamped to the MIDI range); the root's note
      name (with octave number) updates in the header. Piano keys still set
      the root directly as before.
- Deliverable: faster step programming, no page flips.

### Phase 10 — 50 pattern slots (NVS)
- [x] `kPatternCount` 10 → 50 (RAM +4 KB incl. shadow; song slot values stay
      uint8). Global RAM 10%.
- [x] Persistence: single ~2.6 KB **bank blob** per save; legacy 10-slot
      `patN` saves load once and are dropped from NVS on the next save
      (verified on device: `[nvs] legacy patN blobs loaded`).
- [x] UI: `[` / `]` still cycle; quick-jump `p` + two digits (digits captured
      during entry, 3 s timeout, other keys cancel); header shows `pNN` and
      a `p__`/`pN_` prompt while entering; PLAY strip / SONG slots /
      heartbeat all two digits.
- [x] SEQ page grid/labels checked at 50 slots (no layout overflow).
- Deliverable: 50 patterns, same save/load behavior.

### Phase 11 — Song chain 4 → 32 slots
- [x] Engine: `s_song[4]` → `s_song[32]` (`kSongSlots`); `song_advance()` and
      the SPP slot mapping walk 32 slots; slot values 0/1..50 unchanged.
- [x] UI: SONG page draws a **2×8 slot grid** (pattern number / `--` per cell,
      navy = cursor, yellow = playing slot), cursor wraps over all 32 on
      left/right; digit keys 1–8 select slots; run/loop/save kept.
- [x] Persistence: `SavedConfig.song[4]` → `song[32]`; **`kCfgMagic` bumped**
      ("CSY5" → "CSY6") — old configs fall back to defaults with a clear
      serial note (verified on device: `[nvs] old-format config ignored
      (CSY5)`). Patterns unaffected (bank blob).
- Deliverable: 32-pattern chains, loop optional.

### Phase 12 — SD card bring-up (spike) ✅
Cardputer ADV: microSD slot, 8 MB flash, no RTC.
- [x] Pin mapping found (M5GFX board_spec for m5cardputer_adv, generated
      from the official schematic): the slot is a **dedicated 1-bit SDMMC
      bus** — CLK=GPIO40, CMD=GPIO14, D0=GPIO39, D3=GPIO12 pull-up — it
      does NOT share the display's SPI bus (SCLK=36, MOSI=35).
- [x] Driver: `SD_MMC` 1-bit mode (`setPins(40,14,39)` + `begin("/sdcard",
      true)`), not SPI `SD.h`. New module `sd_card.{h,cpp}`: lazy idempotent
      mount/unmount, card info, and the I/O test. The SDMMC host is a
      separate peripheral from the DWC2 USB-OTG host (usb_midi) and the
      display SPI — only CPU cycles are shared.
- [x] Boot-spike I/O test in the real sketch: 1886 MB SDSC card mounts;
      256 KB written (569 KB/s) / read (2583 KB/s) / verified / erased
      under `/card-synth/`.
- [x] Coexistence: the whole test ran while the audio task rendered —
      `underruns=0`, audio load unchanged (3.2%). (USB-MIDI host mode is
      claimed safe by design — different peripheral — to be observed in
      the field.)
- [x] Mount strategy decided: **lazy mount on first access**, idempotent;
      `begin()` fails fast (~100 ms) without a card, so retries are cheap.
- Deliverable: card mounted, file I/O works alongside audio, `un` counter
  stays 0.

### Phase 13 — SD import/export (JSON) ✅
- [x] File layout on the card: `/card-synth/patterns/pNN.json`,
      `/card-synth/song.json`, `/card-synth/fx.json`.
- [x] JSON: small hand-rolled writer + tolerant reader (no JSON lib
      dependency; nested-array-aware int collector + scalar lookups).
- [x] Pattern export/import: root, rests, 16×3 step offsets + a `meta`
      block (osc types, glide) written for reference; **import applies only
      the pattern** (patch untouched — deliberate simplification, cleaner
      for song-wide imports). New per-slot accessors in the sequencer
      (`seq_pat_*`), each clamping and refreshing the tamper shadow.
- [x] Song export/import: the 32-slot chain + loop flag (values clamped
      0..50 on import). FX export/import: octaver + crusher bits/hold.
- [x] **New SD page** in the TAB cycle (between SONG and USB): scrolling
      file list (song, fx, p01..p50) with cached file sizes, cursor wrap,
      ±8 page scroll, ENTER = load, `w` = save, `SAVED`/`LOADED`/`FAILED`
      header flash (self-clearing). Loading a pattern also selects its
      slot; sizes refresh after every operation.
- Deliverable: patterns/songs/FX round-trip through the SD card.

### Phase 14 — Song → WAV export ✅
- [x] Offline render: the song chain walks through the **real engine**
      (per-slot `seq_pat_*` accessors + `synth_seq_trigger`/`synth_render`),
      sample-accurate step boundaries, mono 16-bit 44.1 kHz, 44-byte RIFF
      header (sizes known upfront — no seek). 100 ms release tail; one
      chain pass (loop flag ignored); FX render as configured.
- [x] Voice ownership: new `audio_core_set_bypass(true)` — the render task
      outputs silence and skips `seq_tick`/`synth_render` while the export
      exclusively owns the voice; new `synth_voice_reset()` seeds both
      normalize passes identically (patch/FX untouched).
- [x] Filename: **user-entered name** (name-entry modal on `e`: alphanumeric
      only, ≤ 30 chars, DEL erases, ENTER submits; cancel = the plain `
      key or fn+esc — on the ADV keyboard "ESC" lives behind fn and the
      plain key emits a backtick; blank input falls back to
      `song_<guid>.wav` — GUID v4 from `esp_random()`, hardware RNG).
- [x] Normalize (+0 dB): two-pass render — pass 1 scans the peak (no
      write), pass 2 writes with the gain factor (peak → full scale).
- [x] Chunked inside `loop()` (one ~4 KB buffer per pass, modal screen
      with live %, pass label "peak scan"/"writing", MB counter, and `
      / fn+esc abort deleting the partial file). Piano keys and page keys
      are gated during the name entry and the export.
- Deliverable: normalized WAV on the SD card, playable on a PC.

### Phase 15 — USB drive mode (file transfer) ✅
Requested follow-up to Phase 14: "the Cardputer isn't a USB drive on my
PC — make file transfer easier".
- [x] Probe: USBMSC (TinyUSB device stack) links in the production
      `USBMode=hwcdc` build (core 3.3.13 keeps CONFIG_TINYUSB_ENABLED=y)
      — no FQBN/build change needed; spike sketch under
      `spike/usb_msc_probe/`.
- [x] New `usb_msc.{h,cpp}`: SD page key `u` arms the drive — the port
      switches from USB-Serial-JTAG to the OTG device stack (same one-way
      runtime rule as the MIDI host mode: hardware reset returns). The
      card is served raw via `SD_MMC.readRAW/writeRAW` sector callbacks
      (the core's SD2USBMSC recipe); the firmware does no file I/O while
      the PC owns the sectors (UI locked to a full-screen drive screen).
- [x] Refusals: no card / MIDI host armed (`q`) → `FAILED` flash on the
      SD page.
- Deliverable: the card appears as a removable drive on the PC; WAVs,
  pattern JSONs and the song copy back and forth without touching the
  hardware.

## Version 1.1 (planned 2026-12-04)

Three features scoped with the user (all patch-level / on-device decisions
locked — see the Status entry at the bottom). Ordered smallest-first; each
phase is independently shippable.

### Phase 16 — Sine oscillator
Fourth waveform, cheapest of the batch; no persistence changes.
- [x] Engine: `OscType::Sine = 3`; render branch `sinf(2π·phase)` in both the
      oscillator and the octaver-layer paths (no PolyBLEP needed; the
      `dt > 0` guard stays). No gain change — sine peaks at 1.0 like the
      others, `kOscGain` applies as-is.
- [x] UI: `cycle_osc_type()` modulo 3 → 4; "sin"/"sine" added to
      `kOscShort`/`kOscNames` (PLAY chip `%-3s` and PATCH page `%-6s`
      both already fit the 3/4-char name).
- [x] SD pattern JSON: "sine" added to the `meta` osc name table.
- [x] Persistence: **no NVS bump** — `SavedConfig.osc_type` is already
      `uint8_t` and old saves never contain 3; `synth_set_osc_type()`'s
      validation now admits 3, so saved sine types round-trip.
- [x] Compile verified (58% flash / 23% RAM).
- [ ] CPU check on device via the heartbeat `load=` figure: worst case
      6 sinf/sample (3 oscs + 3 octaver layers) at 44.1 kHz; expected well
      under 25% (Phase 1 measured one sinf/sample = 4.1%). Fallback if
      needed: 1024-entry float table + linear interpolation.
- Deliverable: sine joins the waveform cycle on PLAY/PATCH.

### Phase 17 — OSC fine-tune (patch-level, ±50 cents)
Per-oscillator cents detune for rich unison sounds. **Patch-level** (like
osc type / glide), NOT sequenced per step — the user chose this; the
Pattern struct and the NVS bank blob stay untouched.
- [ ] Engine: `synth_set_osc_fine(osc, int8 cents −50…+50)` + getter;
      `voice_update_targets()` adds `fine/100.0f` to the note before
      `midi_to_freq()`. Octaver layers, glide and the sequencer inherit
      from the same targets; no per-sample cost.
- [ ] Persistence: `SavedConfig` += `int8_t osc_fine[3]`; **`kCfgMagic`
      bumped CSY6 → CSY7**, with the CSY5→CSY6 fallback pattern: old saves
      keep their patterns (bank blob), patch settings load as defaults
      once.
- [ ] UI: PATCH page only (edits apply live as usual). Fine-mode toggle
      mirroring SEQ's `a` ALL-edit: in fine mode `;`/`.` = ±10 cents
      (plain) and ±1 cent (shift) — per the user's ±10-coarse / 1-cent-fine
      choice; the existing semitone/octave combos are unchanged. Mode
      indicator in the PATCH header; `+NNc` shown for the selected osc.
- [ ] SD pattern JSON `meta` optionally writes the fine offsets
      (reference only — import stays patch-untouched).
- [ ] WAV export needs zero changes (renders the live patch).
- Deliverable: unison detune per oscillator, survives save/load.

### Phase 18 — Named song bundles on SD
Multiple songs as **self-contained, shareable single files** (the user
chose bundles over chain-only, and named over numbered slots).
- [ ] Format: `/card-synth/songs/<name>.json`,
      `"type":"cardsynth-songbook","version":1`: the 32-slot chain + loop
      flag + full pattern data (steps/rests/root) for every referenced
      slot, keyed by slot index; a pattern referenced by two slots is
      written once. Worst case ~50 patterns ≈ 20–25 KB.
- [ ] Export: serialize the current chain + every referenced pattern from
      flash slots.
- [ ] Import: read into a **heap buffer with a size cap** (the current
      imports use stack `buf[4100]` — too small for bundles; this is the
      one deliberate change in the import path). Load writes the bundled
      patterns into their recorded flash slots (overwrite documented in
      the README) and loads the chain; slot values clamped 0..50.
- [ ] UI: name entry via the existing WAV-export naming modal
      (alphanumeric, ≤ 30 chars, GUID fallback not needed — a bundle
      requires a name; cancel = `` ` ``). Dynamic scrolling list of
      `songs/*.json` on the SD page below `fx`: ENTER = load, `w` = save
      the current chain as a bundle. `SAVED`/`LOADED`/`FAILED` flash as
      elsewhere.
- [ ] Keep `song.json` untouched — the quick chain-only export stays;
      bundles are the archival/shareable form.
- [ ] README/spec updates for all three features.
- Deliverable: self-contained named songs that move via the SD page or
  USB drive mode.

## Timeline estimate
~4–5 weeks remaining (Phases 2–7). Playable mono synth after Phase 2; sequenced after Phase 3.

## Status
2026-11-30: Spec changed to monophonic (3 oscs, per-osc sequenced offsets, octaver). Plan rewritten. Phases 0–5 complete; Phase 6 (polish) next, then Phase 7 (MIDI). CPU headroom is a non-issue: 3 oscs + octaver (2 oscs) + bitcrusher ≈ well under 10% of core 1.
2026-12-01: Phase 7 (USB-MIDI on-device test) **on hold** — hardware block, resumes when the master device is purchased. Feature batch from todo.md planned as Phases 8–14: per-osc +1-only octaver (folded with Phase 6 gain staging), pattern-editor quick wins, 50 patterns, 32-slot song, SD bring-up spike, JSON import/export, normalized GUID-named WAV export. Awaiting go for development.
2026-12-01: **Phase 8 implemented** (octaver per-osc +1 only, +2 mode removed, gain staged). Compile verified; remaining: on-device listening + heartbeat CPU check.
2026-12-01: **Phase 8 follow-up on device:** the octaver's layer increments were never snapped on no-glide note changes (only on enable / during glide) — layers kept sounding the pitch they had when the octaver was switched on. Fixed with `voice_snap_increments()` used by all three no-glide note-change paths. Fixed on device.
2026-12-01: **Phase 9 implemented** (SEQ: SAVED flash with self-clear, `a` ALL-edit, shift+left/right root octave; D-pad reads shifted variants). Flashed.
2026-12-01: **Heartbeat now prints the render load** (`load=` EMA + `max=`) — PLAN.md assumed the figures were printed but they never were.
2026-12-01: **Phase 10 implemented** (50 patterns, single NVS bank blob with legacy patN migration, `p`+two-digit quick-jump, two-digit displays). Flashed; legacy load verified on device. Remaining: user presses `w` once to complete the NVS migration (bank write + legacy key removal).
2026-12-01: **Phase 11 implemented** (32-slot song chain, SONG page 2×8 grid, digits 1–8, CSY6 config with one-time default fallback — verified on device). Flashed.
2026-12-01: **Root cause of the "sequencer dies after the first note / Space dead / pattern reverts to p01" bug found and fixed:** `s_held[kKeyMapCount]` (14 elements) was indexed by ASCII char code in the piano-key loop — `s_held['z']` wrote ~94 bytes past the array, corrupting neighboring globals (keyboard edge state, page state, loop timers). Landmine present since Phase 2; activated when Phase 10/11 reshuffled the global layout. Fixed by indexing `s_held` by map position everywhere. Verified on device with a live 160 s serial capture: patterns stick across page switches ([ ]→p2..p6 and back), the sequencer runs all steps (playhead s4→s9, load ~18-21%), Space stops it, song chains advance p01→p02 with loop, `[nvs] save ok` (CSY6 config now persisted), zero underruns, no reboots.
2026-12-01: **Phase 12 (SD bring-up spike) complete:** the ADV's microSD is a dedicated 1-bit SDMMC bus (CLK40/CMD14/D0/39, D3=12 pull-up) — not shared with the display SPI. New `sd_card.{h,cpp}` (SD_MMC 1-bit, lazy idempotent mount). Boot spike on the real card: 1886 MB SDSC mounted, 256 KB write 569 KB/s / read 2583 KB/s / verify OK, underruns 0, audio load unchanged. Phase 13 (JSON import/export) next.
2026-12-01: **Phase 13 implemented** (SD page in TAB cycle: JSON round-trip of patterns p01-p50 / song / fx via hand-rolled writer + tolerant reader; per-slot `seq_pat_*` accessors; ENTER=load, w=save; import applies pattern-only, meta informational). Flashed; compile verified. Remaining: user round-trip test on device.
2026-12-01: **Phase 14 implemented** (song -> WAV export: user-named via a name-entry modal with GUID fallback for blank input, offline render through the real engine with audio-core bypass owning the voice, two-pass peak normalize to +0 dB, chunked modal export screen with ESC abort). Flashed; compile verified. Remaining: user on-device export test. All 15 phases (0-14) of the plan are now implemented.
2026-12-01: **Phase 14 UX fix:** cancel/abort is now the plain ` key (and fn+esc) — on the ADV keyboard ESC lives behind fn and the plain top-left key emits a backtick, which the alphanumeric name filter silently rejected. Export screen now labels the two normalize passes ("pass 1/2: peak scan" shows 0.0 MB by design; "pass 2/2: writing" moves the MB counter).
2026-12-01: **Phase 15 implemented** (USB drive mode: `u` on the SD page serves the whole card as a USB mass-storage drive over the same cable, raw sector callbacks via USBMSC — which links in the production hwcdc build; hardware reset returns; refusals on no card / MIDI host armed). Flashed; compile verified. Remaining: user transfer test (badending.wav).
2026-12-01: **WAV export truncation bug fixed (root cause of the "missing badending.wav"):** the pass-finish closed/verified the file while the final partial render buffer (1140 bytes of the release tail) was still unwritten, then the failure path deleted the file. Order fixed (write final buffer -> close -> verify on card), `fail()` made idempotent. Verified end to end on device + PC: `export done: badending.wav, 5521 KB, gain 2.217 (verified on card)`, file present at the exact expected size (5,653,664 B) with a valid RIFF/WAVE header (mono 44.1 kHz 16-bit, 64.1 s).
2026-12-01: **Pre-0.1 fixes:** (1) USB-MIDI diagnostics page dropped — TAB cycle is PLAY/SEQ/PATCH/FX/SONG/SD; sync state still shows in the SEQ header, `q` unchanged. (2) Song end without loop now lets the **final step ring for its full duration** (one silent tail step, then release) — previously the stop fired in the same iteration as the last step's trigger, cutting it to the 10 ms release ramp; the exported WAV was already correct because it renders the tail. Same fix in the MIDI-slave path; the tail flag clears on every transport start. (3) SEQ page playhead and SONG page playing-slot highlight now **refresh live while playing** (the pages redraw on the 10 Hz playing cadence, not only on user events).
2026-12-01: **Roland link test blocked on hardware** — the T-8/S-1 refuse to connect without VBUS (the S3 cannot source it; the USB page showed `enum new=0`). The gadget path (Phase 7 device role) became the sync solution.
2026-12-02: **Phase 7 complete — USB-MIDI device (gadget) role (`i`)**: CardSynth is a class-compliant USB-MIDI device; the RG-808 (host, supplies VBUS) drives tempo/transport — **verified live on hardware with the RG-808's new master mode**. Slave logic reused from the host-reader port (parser, tempo lock, transport, SPP); bytes come from the gadget's OUT endpoint via a strong `tud_midi_rx_cb`.
2026-12-02: **Master's START auto-selects the transport**: the song chain plays when it has content (from its first filled slot), else the currently selected pattern — decided on every START, not sticky from the last run.
2026-12-02: **MIDI master (out) mode (`q`)** — the sequencer's internal tempo/transport drives the wire (24 clocks/quarter + START/STOP, emitter task on the internal transport, 1 ms scheduling); auto-arms the device role when nothing is armed (RG-808-as-slave topology); mutual exclusion with incoming transport while on; SPACE starts the internal transport in master mode (was incorrectly taking the slave-join path — the "running but silent" bug). Verified end-to-end from the PC with `test\midirecv.exe` (clock rate = internal tempo, START/STOP edges). The Roland host path stays dormant (VBUS hardware block) — `q` no longer arms it.
2026-12-02: **Shipped as 1.0.**
**All phases (0-15) implemented. todo.md fully covered.**
2026-12-04: **1.1 scoped** (feasibility studied across synth_engine /
sequencer / sd_files / main): Phase 16 sine oscillator (no persistence
changes, CPU check via heartbeat), Phase 17 patch-level ±50-cent per-osc
fine-tune (CSY7 config bump with CSY6 fallback; Pattern struct untouched),
Phase 18 named self-contained song bundles on the SD card (heap-buffer
import path, naming modal reused, `song.json` stays). User decisions
locked: patch-level detune, bundle files, named slots, ±10-plain/1-cent-
shift editing. All DSP is one-line-level; the real work is persistence
plumbing and the SD page UI. Roughly a week total. Awaiting go.
2026-12-04: **Phase 16 implemented** (sine as the 4th waveform:
`OscType::Sine`, `sine_sample()` = `sinf(2π·phase)` in both the oscillator
and octaver-layer render paths, `cycle_osc_type()` %4, "sin"/"sine" in
`kOscShort`/`kOscNames`, "sine" in the SD meta name table, README/spec
waveform lists updated; no NVS change needed — `osc_type` is `uint8_t`
and old saves never hold 3). Compile verified: 58% flash / 23% RAM.
Remaining (deferred to the morning): flash to the device, heartbeat CPU
check (expected ≪25% worst case; LUT fallback stands by), listen test,
and a user save (`w`) to confirm the sine type survives NVS round-trip.
