# CardSynth - a simple synthesizer for Cardputer ADV

## General Info
CardSynth is a simple, monophonic synthesizer for Cardputer ADV.

## Features
- oscillator types: square, sawtooth, pulse, sine — per pattern
- 3 oscillators running simultaneously
  - each one can be pitched -36/+36 semitones max (to build chords and other intervals)
  - pitch of each oscillator can be sequenced, e.g. step 1 - +3 semitones, step 2 - +5 semitones etc.
- 16-step sequencer
  - supported pattern scales: 1/1, 1/2, 1/4, 1/8, 1/16 (default) — per pattern
  - tempo 20..300 BPM — per pattern (a song chain runs each pattern at
    its own tempo)
- glide (portamento) — per pattern
- per-oscillator fine-tune, ±50 cents — per pattern (unison-detune
  thickness survives pattern switches)
- FX
  - bitcrusher
  - octaver, +1 octave applied to all 3 oscillators (to build even bigger chords)
  - FX settings are per pattern
- save patterns up to 50
- chain up to 32 patterns in song mode, song loop support
- USB-MIDI sync via USB-C, both directions (verified against the RG-808):
  - slave mode (`i`): follows a USB-MIDI master — clock (24/quarter),
    START/STOP/CONTINUE + song position; a master's START plays the song
    chain when it has content, else the selected pattern
  - master mode (`q`): CardSynth's internal clock/transport drives a
    slave (set the RG-808's MIDI OUT to OFF)
  - the Roland T-8/S-1 works as master only with its own power (the S3
    cannot supply VBUS); as a slave it accepts the CardSynth's OUT stream