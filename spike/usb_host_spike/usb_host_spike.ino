// ============================================================
// CardSynth Phase 0 spike — USB host enumeration test
// ============================================================
// Purpose: does the Cardputer ADV's USB-C port enumerate a Roland
// T-8 / S-1 (class-compliant USB-MIDI device) when acting as USB
// host? Everything is logged to the LCD because the USB port is
// reclaimed by the host stack (no serial monitor in host mode).
//
// REQUIRED Arduino IDE settings (Tools menu):
//   - USB CDC On Boot : Disabled   (mandatory — CDC conflicts with host mode)
//   - Flash size / PSRAM per the ADV defaults
//
// Usage on device:
//   1. Flash and boot: screen shows "press any key".
//   2. Press any key -> enters HOST MODE.
//   3. Plug the Roland in (or plug cable first, order noted in PLAN).
//   4. Screen shows device attach/detach + VID:PID + device class.
//
// To re-flash afterwards: just flash again — the USB-Serial-JTAG
// auto-reset circuitry enters the ROM bootloader even with CDC off.
// ============================================================

#include <M5Unified.h>
#include "usb/usb_host.h"   // IDF usb_host stack; if this include fails, try "usb/host/usb_host.h"

static usb_host_client_handle_t s_client = nullptr;
static usb_device_handle_t s_dev = nullptr;
static volatile uint8_t s_new_addr = 0;      // device address waiting to be opened
static volatile bool s_dev_gone = false;
static volatile int s_lib_count = -1;        // last known device count from the library
static bool s_host_mode = false;

static const char *status_line = "any key -> HOST MODE";

// ---- client event callback (async) ------------------------
static void IRAM_ATTR client_event_cb(const usb_host_client_event_msg_t *msg, void *arg) {
  (void)arg;
  switch (msg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
      s_new_addr = msg->new_dev.address;   // handled in loop()
      break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
      s_dev_gone = true;                   // handled in loop()
      break;
  }
}

static void start_host_mode() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setCursor(0, 0);
  M5.Display.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  M5.Display.println("== HOST MODE ==");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  usb_host_config_t hc = {};
  hc.skip_phy_setup = false;
  hc.intr_flags = ESP_INTR_FLAG_LEVEL1;
  esp_err_t err = usb_host_install(&hc);
  M5.Display.printf("install:  %s\n", esp_err_to_name(err));

  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.async.client_event_callback = client_event_cb;
  cc.async.callback_arg = nullptr;
  err = usb_host_client_register(&cc, &s_client);
  M5.Display.printf("client:   %s\n", esp_err_to_name(err));

  M5.Display.println("plug in Roland now...");
}

static void show_device(const usb_device_desc_t *d) {
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.printf("\nDEVICE ATTACHED\n");
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.printf("VID:PID  %04x:%04x\n", d->idVendor, d->idProduct);
  M5.Display.printf("class    0x%02x sub 0x%02x\n", d->bDeviceClass, d->bDeviceClass ? d->bDeviceClass : 0);
  M5.Display.printf("USB ver  %x.%x%x\n", (d->bcdUSB >> 8) & 0xF, (d->bcdUSB >> 4) & 0xF, d->bcdUSB & 0xF);
  // Roland expected: class 0xEF (audio composite) with MIDI in interfaces
  if (d->bDeviceClass == 0xEF || d->bDeviceClass == 0x00) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.println("class OK for composite/MIDI");
  }
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
}

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(1);
  M5.Display.setTextScroll(true);
  M5.Display.setTextSize(1);
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.println("CardSynth USB host spike\n");
  M5.Display.println(status_line);
}

void loop() {
  if (!s_host_mode) {
    M5.update();
    if (M5.Keyboard.isPressed()) {
      auto st = M5.Keyboard.keysState();
      if (!st.keys.empty() || st.enter || st.tab || st.backspace || st.del) {
        s_host_mode = true;
        start_host_mode();
      }
    }
    delay(20);
    return;
  }

  // --- host mode pump ---
  uint32_t lib_flags = 0;
  usb_host_lib_handle_events(pdMS_TO_TICKS(20), &lib_flags);
  if (s_client) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));

  // library-level device count (fires even if client plumbing misbehaves)
  usb_host_lib_info_t info = {};
  if (usb_host_lib_get_info(&info) == ESP_OK && (int)info.num_devices != s_lib_count) {
    s_lib_count = (int)info.num_devices;
    M5.Display.setTextColor(TFT_ORANGE, TFT_BLACK);
    M5.Display.printf("lib devices: %d\n", s_lib_count);
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  }

  if (s_new_addr) {
    uint8_t addr = s_new_addr;
    s_new_addr = 0;
    esp_err_t err = usb_host_device_open(s_client, addr, &s_dev);
    M5.Display.printf("open(%u): %s\n", addr, esp_err_to_name(err));
    if (err == ESP_OK && s_dev) {
      const usb_device_desc_t *desc = nullptr;
      if (usb_host_get_device_descriptor(s_dev, &desc) == ESP_OK && desc) {
        show_device(desc);
      } else {
        M5.Display.println("desc read failed");
      }
    }
  }

  if (s_dev_gone) {
    s_dev_gone = false;
    s_dev = nullptr;
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.println("\nDEVICE GONE");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  }

  delay(10);
}
