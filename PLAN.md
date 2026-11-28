# CardSynth — Development Plan

A barebones 6-voice polyphonic synthesizer for the M5Stack Cardputer ADV.
Spec: see `spec.md`. Scope locked: **no filter, no ADSR, no LFO, no chorus/delay/reverb — bitcrusher is the only FX.**

## Architecture decisions

- **Framework:** Arduino-ESP32 core + M5Unified/M5GFX (`CardputerADV` profile) for display, keyboard and speaker. USB host code uses the IDF `usb_host` stack underneath.
- **Audio out:** one processing pipeline, two sinks — internal speaker (M5Unified amp path) and the 3.5 mm output-only jack. Verify in Phase 0 whether the jack shares the same PWM-derived analog path (expected on ESP32-S3 hardware without a DAC chip); line-out quality then mirrors the speaker path. Grove I2S DAC is the fallback if the jack is unacceptably noisy — decision deferred until after bring-up.
- **Sample rate target:** 44.1 kHz. Internal SRAM only — no PSRAM needed for audio buffers.
- **Synth engine:** 6 voices, polyBLEP-corrected square / sawtooth / pulse. Voice = oscillator × on/off with a fixed de-click ramp. No envelope, no filter, no LFO. Glide (portamento) = frequency slew per voice. Voice stealing: oldest-note rotation.
- **FX:** bitcrusher only, applied post voice-sum. Parameters: bit depth and sample-rate (hold) factor, user-editable. Near-zero CPU cost.
- **Sequencer:** 16 steps, step-resolution semantics — each step fires notes at the selected rate (1/1, 1/2, 1/4, 1/8, 1/16 default). Internal clock for now; MIDI slave mode added in the final phase.
- **MIDI sync (final phase):** incoming only, no MIDI OUT, no notes in. Cardputer acts as USB host over its USB-C port, receiving MIDI clock + start/stop from a Roland T-8 or S-1 (class-compliant USB device, connected via C-to-C cable). MIDI transport switches the clock source automatically. Nothing else in the build depends on this — the sequencer runs on internal clock until this phase lands.
- **Persistence:** 10 pattern slots + song chains in NVS or LittleFS.
- **Song mode:** chain of up to 4 pattern indices, with loop option.
- **User-editable parameters:** tempo, osc type, glide time, bitcrusher amount. 4-page UI: SEQ / PATCH / FX / SONG.

## Risk register

| Risk | Severity | Mitigation |
|---|---|---|
| USB MIDI host enumeration with Roland (OTG role over C-to-C, VBUS sourcing) | High | Deferred to the final phase so nothing else is blocked. A ready spike sketch exists at `spike/usb_host_spike/`. Fallbacks: Roland on battery power, Grove USB-host adapter, or internal-clock-only for v1. |
| 3.5 mm jack quality (shared PWM path) | Low | Listen test in Phase 0; Grove I2S DAC fallback. |
| UI density on 135×240 display | Low | 4 fixed pages, 8 px per step column; keyboard doubles as 1–2 octave musical keyboard with modifier keys for pages. |

## Phases

### Phase 0 — Bring-up (2–3 days)
- [x] Toolchain: Arduino-ESP32 + M5Unified/M5GFX, build + flash loop established (compile verified)
- [ ] Display, keyboard, speaker output verified on the ADV
- [ ] 3.5 mm jack listen test (shared PWM path confirmed or rejected)
- Deliverable: hardware validated
- Note: the USB-host spike sketch is already written (`spike/usb_host_spike/usb_host_spike.ino`) and waits for the final phase. No longer a go/no-go gate for anything else.

### Phase 1 — Audio core (2–3 days)
- [x] FreeRTOS audio task, ring buffer, sink switch (speaker / jack)
- [x] CPU-headroom measurement, lock 44.1 kHz — measured: **4.1% load (max 4.7%), 0 underruns** for one sinf/sample voice; ES8311 codec confirmed on the ADV speaker path
- Deliverable: silent-but-stable audio pipeline — **delivered**

### Phase 2 — Synth engine (~1 week)
- [ ] Voice struct, polyBLEP square / saw / pulse
- [ ] 6-voice allocation with oldest-note stealing
- [ ] Glide, de-click ramps
- [ ] Keyboard-as-piano live note entry
- Deliverable: playable keyboard synth, no sequencer

### Phase 3 — Sequencer (~1 week)
- [ ] Internal clock with tempo control (designed so a clock source can be swapped in later)
- [ ] 16 steps, 5 step resolutions (1/1 … 1/16, default 1/16)
- [ ] Step grid UI, pattern select, play/stop
- Deliverable: standalone groovebox

### Phase 4 — FX: bitcrusher (2–3 days)
- [ ] Bit-depth + sample-hold crusher post voice-sum
- [ ] Amount control on FX page
- Deliverable: full signal chain complete

### Phase 5 — Persistence + song mode (~1 week)
- [ ] 10 pattern slots in NVS/LittleFS
- [ ] Song chain of up to 4 patterns, loop mode
- Deliverable: everything except MIDI sync is feature-complete

### Phase 6 — Polish (3–5 days)
- [ ] Gain staging, tuning table accuracy
- [ ] Pop-free transitions everywhere
- [ ] Battery drain check

### Phase 7 — MIDI sync integration (final stage, ~1 week + spike time)
- [ ] USB OTG host spike with Roland T-8/S-1: does it enumerate, does VBUS hold? (sketch ready)
- [ ] USB host MIDI class driver (parse clock/start/stop from event pipe)
- [ ] Clock slave + transport, step re-anchoring on stop, auto fallback to internal clock
- Deliverable: syncs with T-8/S-1, or documented fallback decision if the hardware refuses

## Timeline estimate
4–6 weeks to everything except MIDI sync; add ~1–1.5 weeks for the MIDI final stage. Playable keyboard synth after ~2 weeks; sequenced groovebox after ~3.

## Status
Plan updated: MIDI sync moved to the final phase. **Development not started** — awaiting go-ahead. Next step when approved: Phase 0 bring-up sketch.
