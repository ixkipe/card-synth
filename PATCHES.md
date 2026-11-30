# Third-party library patches

The build uses libraries cloned into the Arduino sketchbook
(`C:\Users\user\Documents\Arduino\libraries\`). These are edited in place;
this file records every local change so a reinstall can be re-patched.

## M5Cardputer 1.2.0 — `src/utility/Keyboard/KeyboardReader/TCA8418.cpp`

**Bug:** On the Cardputer ADV, the TCA8418 keyboard controller's 10-deep
key event FIFO overflows during fast multi-key playing (each press and
release is one event; bursts outpace the scan loop). The stock reader
processes one event per pass and clears only INT_STAT bit 0, so the stuck
overflow bit (bit 1) prevents the INT line from re-asserting. Result: the
keyboard dies completely until the next reset while the UI loop and audio
keep running (notes stuck held). Verified by serial telemetry: heartbeats
continued with `voices=6` frozen during the "freeze" state.

**Patch:** `update()` now drains the whole FIFO in one pass (`getEvent()`
until it returns 0, max 11 iterations) and clears both interrupt bits
(`writeRegister8(REG_INT_STAT, 0x03)`). Matches the correct pattern the
bundled Adafruit driver's own `flush()` uses.

**Patch 2 (Phase 3):** FIFO overflow (bit 1, read before the drain) is
counted in `_stat_overflow`, exposed via `stat_overflow()` /
`readerStats()` (4th out-param). An earlier variant that cleared
`_key_list` on overflow made input worse and was reverted. Also:
`KeyboardReader.h` gained `stat_overflow()`. During debugging `update()`
traced every raw key event to serial (`[kev]` lines); that trace was
removed again once the input mystery was solved.
