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
