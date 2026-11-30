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

### Phase 2 — Mono synth engine (rework; ~3–4 days)
- [x] PolyBLEP square / saw / pulse oscillators (built in the poly phase, reused)
- [x] De-click ramps, glide, last-note-priority mono voice (rework from 6-voice poly)
- [ ] 3-oscillator voice: per-osc semitone offset −36/+36, static offsets editable live
- [ ] Patch page UI: osc select (1/2/3), offset edit, osc type, glide
- [x] Keyboard-as-piano live input (single key at a time)
- [x] Freeze safety nets: TCA8418 FIFO patch, ISR-storm auto-recovery, core-0 watchdog (NVS dump + boot replay)
- Deliverable: playable mono synth — one key produces a 3-osc chord

### Phase 3 — Sequencer (~1 week)
- [ ] Internal clock with tempo control (clock source designed swappable)
- [ ] 16 steps × 3 per-osc offsets; step resolutions 1/1 … 1/16 (default 1/16)
- [ ] Step edit UI (select step, select osc, edit offset); per-pattern root note
- [ ] Pattern select, play/stop; sequencer walks osc offsets over the held/root note
- Deliverable: standalone groovebox

### Phase 4 — FX: bitcrusher + octaver (2–3 days)
- [ ] Bitcrusher: bit depth + sample-hold, post voice-sum
- [ ] Octaver: +1 / +2 octave copies of the voice (off / +1 / +2 / both)
- [ ] FX page: crusher amount, octaver mode
- Deliverable: full signal chain

### Phase 5 — Persistence + song mode (~4 days)
- [ ] 10 pattern slots in NVS (16 steps × 3 int8 offsets + meta each)
- [ ] Song chain of up to 4 patterns, loop mode
- Deliverable: everything except MIDI is feature-complete

### Phase 6 — Polish (3–5 days)
- [ ] Gain staging (3 oscs + octaver sum), tuning table accuracy
- [ ] Pop-free transitions, sequencer boundary clicks
- [ ] Battery drain check

### Phase 7 — MIDI sync integration (final stage, ~1 week + spike)
- [ ] USB OTG host spike with Roland T-8/S-1 (sketch ready at `spike/usb_host_spike/`)
- [ ] USB host MIDI class driver (clock + start/stop parse)
- [ ] Clock slave + transport, step re-anchoring on stop, auto fallback to internal clock
- Deliverable: syncs with T-8/S-1, or documented fallback decision

## Timeline estimate
~4–5 weeks remaining (Phases 2–7). Playable mono synth after Phase 2; sequenced after Phase 3.

## Status
2026-11-30: Spec changed to monophonic (3 oscs, per-osc sequenced offsets, octaver). Plan rewritten. Phases 0–1 complete; Phase 2 rework pending. CPU headroom is a non-issue: 3 oscs + octaver (2 oscs) + bitcrusher ≈ well under 10% of core 1.
