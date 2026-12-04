## Pattern editor
- key that toggles step editing for 3 oscillators simultaneously (e.g. if you don't want to change screens 3 times just to set step 3 to -5 on all 3 oscillators, you can press a key that will turn on simultaneous editing; good for lead synths)
- set -1/0/+1 octave for root note
- display "saved" when you save a pattern, just like in song mode
- store more than 10 patterns? Can we do 50?

## FX
- octaver seems to work for the root note only, needs to work for all 3 oscillators for the current notes playing (e.g. if the current notes playing are C4, E4, G4, then octaver with +1 mode should play notes C5, E5 and G5)
- remove octaver +2 mode, leave only +1

## Song mode
- chain more than 4 patterns? Can we do 32?

## Persistence
Cardputer ADV has SD card support, with that in mind it should be used to store data:
- pattern info (import/export)
- song info (import/export)
- FX settings
- export song to WAV in song_{random GUID}.wav format, normalize (+0db) before export

## MIDI Sync
USB-MIDI sync development is currently paused because of a hardware block. The development will resume once all necessary hardware has been purchased.

## Version 1.1 (2026-12-04, implemented — see PLAN.md Phases 16-20)
- sine waveform (4th type in the `o` cycle)
- per-oscillator pitch fine-tuning, ±50 cents (rich unison sounds)
- per-pattern scale / tempo / fine-tune / FX / osc types / glide (Phase 19)
- multiple named songs on the SD card as self-contained bundles;
  named pattern files; fx.json/song.json retired (Phase 18)
- "new project": erase all patterns + song from flash, factory settings
  back, yellow-! warning + confirmation (`n` on the SONG page)