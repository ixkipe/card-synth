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

// render task phase markers
enum RenderPhase : uint8_t {
  RP_NONE = 0,
  RP_WAIT = 1,          // waiting for a free buffer (queue receive)
  RP_FILL = 2,          // inside synth_render
  RP_PLAY = 3,          // inside M5.Speaker.playRaw
};

extern volatile uint32_t diag_loop_ms;    // esp_timer ms of last UI loop pass
extern volatile uint8_t  diag_loop_phase;
extern volatile uint32_t diag_render_ms;  // esp_timer ms of last render pass
extern volatile uint8_t  diag_render_phase;

// keyboard health, updated by the UI loop for the stall dump
extern volatile uint32_t diag_kbd_isr;
extern volatile uint32_t diag_kbd_ev;
extern volatile uint32_t diag_kbd_storm;  // storm-recovery events

void diag_render_tick(uint8_t phase);     // called by the render task each step

} // namespace cardsynth
