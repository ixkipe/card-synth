#pragma once
// Shared diagnostics between the UI loop and the audio task.
// The audio task acts as a software watchdog: if the UI loop's tick
// goes stale, it dumps the loop phase + task states and reboots.

#include <stdint.h>

namespace cardsynth {

// loop phase markers (set by the UI loop, read at stall time)
enum LoopPhase : uint8_t {
  LP_NONE = 0,
  LP_M5_UPDATE = 1,     // M5.update() (buttons/power)
  LP_KBD_UPDATE = 2,    // M5Cardputer.update() (keyboard I2C read)
  LP_KEYS = 3,          // key edge handling / synth note events
  LP_DRAW = 4,          // display redraw
  LP_DELAY = 5,         // idle delay
};

extern volatile uint32_t diag_loop_ms;   // esp_timer ms of last loop pass
extern volatile uint8_t  diag_loop_phase;

void diag_check_loop();   // called by the audio task each buffer

} // namespace cardsynth
