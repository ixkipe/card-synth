#include "audio_core.h"
#include "diag.h"

#include <M5Unified.h>
#include "synth_engine.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"

#include <atomic>
#include <cmath>

namespace cardsynth {

static constexpr uint8_t kStreamChannel = 0;

static int16_t s_buffers[kBufferCount][kFramesPerBuf];
static QueueHandle_t s_free_q = nullptr;   // buffer indexes released by the speaker task
static TaskHandle_t  s_task     = nullptr;
static volatile uint32_t s_release_ptr[kBufferCount]; // map data ptr -> index

static std::atomic<bool> s_running{ true };   // master mute gate (stream stays alive)
static AudioStats s_stats{};

// ------------------------------------------------------------------
// software watchdog: the audio task is independent of the UI loop,
// so it can detect and report an UI stall from a live context.
// ------------------------------------------------------------------
void diag_check_loop() {
  static bool reported = false;
  uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
  uint32_t gap = now_ms - diag_loop_ms;
  if (reported || gap < 3000) return;
  reported = true;

  Serial.println("[WDT] UI loop stalled!");
  Serial.printf("[WDT] stall gap %u ms, loop phase %u\n", (unsigned)gap, (unsigned)diag_loop_phase);
#if configUSE_TRACE_FACILITY
  {
    static TaskStatus_t sts[20];
    UBaseType_t n = uxTaskGetSystemState(sts, 20, nullptr);
    for (UBaseType_t i = 0; i < n; i++) {
      Serial.printf("[WDT] task %s state=%u prio=%u hwm=%u\n",
                    sts[i].pcTaskName, (unsigned)sts[i].eCurrentState,
                    (unsigned)sts[i].uxCurrentPriority, (unsigned)sts[i].usStackHighWaterMark);
    }
  }
#else
  Serial.println("[WDT] trace facility disabled, no task dump");
#endif
  Serial.println("[WDT] rebooting");
  vTaskDelay(pdMS_TO_TICKS(300));
  esp_restart();
  for (;;) {}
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
  const bool run = s_running.load(std::memory_order_relaxed);
  int16_t *out = s_buffers[idx];
  synth_render(out, kFramesPerBuf);
  if (!run) {
    for (size_t n = 0; n < kFramesPerBuf; n++) out[n] = 0;
  }
}

static void render_task(void *) {
  const uint64_t buffer_time_us = (uint64_t)kFramesPerBuf * 1000000ULL / kSampleRate;
  float ema = 0.0f, peak = 0.0f;

  for (;;) {
    int idx = -1;
    if (xQueueReceive(s_free_q, &idx, pdMS_TO_TICKS(100)) != pdTRUE) {
      s_stats.underruns++;   // starved: nothing was ready in a whole buffer period
      continue;
    }
    uint64_t t0 = esp_timer_get_time();
    diag_check_loop();     // software watchdog on the UI loop
    fill_buffer(idx);
    uint64_t dt = esp_timer_get_time() - t0;
    float load = 100.0f * (float)dt / (float)buffer_time_us;
    ema = ema * 0.9f + load * 0.1f;
    peak = (load > peak) ? load : peak * 0.999f;   // slow decay
    s_stats.load_pct = ema;
    s_stats.load_pct_max = peak;
    s_stats.buffers_rendered++;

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
  return true;
}

void audio_core_set_running(bool run) { s_running = run; }
bool audio_core_running()             { return s_running.load(); }
const AudioStats &audio_core_stats()  { return s_stats; }

} // namespace cardsynth
