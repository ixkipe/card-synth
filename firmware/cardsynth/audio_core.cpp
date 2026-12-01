#include "audio_core.h"
#include "diag.h"

#include <M5Unified.h>
#include <Preferences.h>
#include "synth_engine.h"
#include "sequencer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"

#include <atomic>
#include <cmath>
#include <cstring>

namespace cardsynth {

static constexpr uint8_t kStreamChannel = 0;

static int16_t s_buffers[kBufferCount][kFramesPerBuf];
static QueueHandle_t s_free_q = nullptr;   // buffer indexes released by the speaker task
static TaskHandle_t  s_task     = nullptr;
static volatile uint32_t s_release_ptr[kBufferCount]; // map data ptr -> index

static std::atomic<bool> s_running{ true };   // master mute gate (stream stays alive)
static std::atomic<bool> s_bypass{ false };   // WAV export owns the synth voice
static AudioStats s_stats{};

// ------------------------------------------------------------------
// software watchdog: an independent low-priority task on core 0 that
// watches BOTH the UI loop and the render task. Diagnostics are saved
// to NVS before anything else, so they survive even if USB and SPI are
// wedged at stall time; setup() replays the dump on the next boot.
// ------------------------------------------------------------------
static void build_dump(char *buf, size_t len, uint32_t now_ms) {
  size_t p = 0;
  p += snprintf(buf + p, len - p, "UI gap %u ms phase %u | RENDER gap %u ms phase %u\n",
                (unsigned)(now_ms - diag_loop_ms), (unsigned)diag_loop_phase,
                (unsigned)(now_ms - diag_render_ms), (unsigned)diag_render_phase);
  const AudioStats &s = s_stats;
  p += snprintf(buf + p, len - p, "kbd isr=%u ev=%u storms=%u\n",
                (unsigned)diag_kbd_isr, (unsigned)diag_kbd_ev, (unsigned)diag_kbd_storm);
  p += snprintf(buf + p, len - p, "bufs %u underruns %u load %.1f%% max %.1f%%\n",
                s.buffers_rendered, s.underruns, s.load_pct, s.load_pct_max);
#if configUSE_TRACE_FACILITY
  {
    static TaskStatus_t sts[20];
    UBaseType_t n = uxTaskGetSystemState(sts, 20, nullptr);
    for (UBaseType_t i = 0; i < n && p < len - 64; i++) {
      p += snprintf(buf + p, len - p, "task %s st=%u pri=%u hwm=%u\n",
                    sts[i].pcTaskName, (unsigned)sts[i].eCurrentState,
                    (unsigned)sts[i].uxCurrentPriority, (unsigned)sts[i].usStackHighWaterMark);
    }
  }
#else
  p += snprintf(buf + p, len - p, "trace facility disabled\n");
#endif
}

static void diag_check_now(uint32_t now_ms) {
  static bool reported = false;
  if (reported) return;
  bool loop_stale  = diag_loop_ms   && (now_ms - diag_loop_ms)   > 3000;
  bool rend_stale  = diag_render_ms && (now_ms - diag_render_ms) > 3000;
  if (!loop_stale && !rend_stale) return;
  reported = true;

  static char dump[1024];
  build_dump(dump, sizeof(dump), now_ms);

  // persist first: survives wedged USB/SPI and the reboot itself.
  // no serial/display attempts here: at stall time those paths can be
  // blocked by the wedged core, and the reboot must not depend on them.
  {
    Preferences prefs;
    prefs.begin("diag", false);
    prefs.putString("dump", dump);
    prefs.end();
  }
  esp_restart();
  for (;;) {}
}

static void wdt_task(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!diag_loop_ms || !diag_render_ms) continue;   // not primed yet
    diag_check_now((uint32_t)(esp_timer_get_time() / 1000ULL));
  }
}

// called by the render task each iteration (cheap)
void diag_render_tick(uint8_t phase) {
  diag_render_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
  diag_render_phase = phase;
}

// ------------------------------------------------------------------
// buffer release callback: runs in the M5 speaker task context.
// The released buffer may be refilled and queued again.
// ------------------------------------------------------------------
static void on_buffer_release(void *args, const void *data, uint8_t channel) {
  (void)args; (void)channel;
  int idx = -1;
  for (int i = 0; i < kBufferCount; i++) {
    if (s_release_ptr[i] == (uint32_t)(uintptr_t)data) { idx = i; break; }
  }
  if (idx < 0) return;
  if (uxQueueSpacesAvailable(s_free_q) == (UBaseType_t)kBufferCount - 1) {
    // everything is free: the stream already went silent
    s_stats.underruns++;
  }
  xQueueSend(s_free_q, &idx, 0);
}

// ------------------------------------------------------------------
static void fill_buffer(int idx) {
  int16_t *out = s_buffers[idx];
  if (s_bypass.load(std::memory_order_relaxed)) {
    // export mode: silence — the offline render owns the voice
    memset(out, 0, kFramesPerBuf * sizeof(int16_t));
    return;
  }
  const bool run = s_running.load(std::memory_order_relaxed);
  synth_render(out, kFramesPerBuf);
  if (!run) {
    for (size_t n = 0; n < kFramesPerBuf; n++) out[n] = 0;
  }
}

static void render_task(void *) {
  const uint64_t buffer_time_us = (uint64_t)kFramesPerBuf * 1000000ULL / kSampleRate;
  float ema = 0.0f, peak = 0.0f;

  for (;;) {
    diag_render_tick(RP_WAIT);
    int idx = -1;
    if (xQueueReceive(s_free_q, &idx, pdMS_TO_TICKS(100)) != pdTRUE) {
      s_stats.underruns++;   // starved: nothing was ready in a whole buffer period
      continue;
    }
    uint64_t t0 = esp_timer_get_time();
    diag_render_tick(RP_FILL);
    // sequencer clock: ~5.8 ms cadence from this task, far tighter than
    // the UI loop. Due steps fire before the buffer render so the new
    // offsets land in the same audio block. (Skipped in export bypass:
    // the offline render owns the voice and the transport.)
    if (!s_bypass.load(std::memory_order_relaxed)) seq_tick();
    fill_buffer(idx);
    uint64_t dt = esp_timer_get_time() - t0;
    float load = 100.0f * (float)dt / (float)buffer_time_us;
    ema = ema * 0.9f + load * 0.1f;
    peak = (load > peak) ? load : peak * 0.999f;   // slow decay
    s_stats.load_pct = ema;
    s_stats.load_pct_max = peak;
    s_stats.buffers_rendered++;

    diag_render_tick(RP_PLAY);
    if (!M5.Speaker.playRaw(s_buffers[idx], kFramesPerBuf, kSampleRate,
                            /*stereo*/ false, /*repeat*/ 1, kStreamChannel,
                            /*stop_current*/ false)) {
      s_stats.underruns++;
      xQueueSend(s_free_q, &idx, 0);   // re-try this buffer later
    }
  }
}

// ------------------------------------------------------------------
bool audio_core_start() {
  if (s_task) return true;
  s_free_q = xQueueCreate(kBufferCount, sizeof(int));
  if (!s_free_q) return false;
  M5.Speaker.setBufferReleaseCallback(nullptr, on_buffer_release);

  for (int i = 0; i < kBufferCount; i++) {
    s_release_ptr[i] = (uint32_t)(uintptr_t)s_buffers[i];
    fill_buffer(i);
    if (!M5.Speaker.playRaw(s_buffers[i], kFramesPerBuf, kSampleRate, false, 1, kStreamChannel, false)) {
      return false;
    }
  }
  if (xTaskCreatePinnedToCore(render_task, "synth-audio", 4096, nullptr,
                              /*prio*/ 5, &s_task, /*core*/ 1) != pdPASS) {
    return false;
  }
  // independent watchdog on core 0 (lowest priority, tiny stack)
  TaskHandle_t wdt_handle = nullptr;
  if (xTaskCreatePinnedToCore(wdt_task, "wdt", 4096, nullptr,
                              /*prio*/ 1, &wdt_handle, /*core*/ 0) != pdPASS) {
    return false;
  }
  return true;
}

void audio_core_set_running(bool run) { s_running = run; }
bool audio_core_running()             { return s_running.load(); }
void audio_core_set_bypass(bool bypass) { s_bypass = bypass; }
bool audio_core_bypass()              { return s_bypass.load(); }
const AudioStats &audio_core_stats()  { return s_stats; }

} // namespace cardsynth
