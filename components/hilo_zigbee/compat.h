// The few Arduino functions the Zigbee code uses, on top of ESP-IDF and ESPHome.
#pragma once
#ifdef HILO_ZIGBEE_IMPL  // ESPHome includes every header in main.cpp; this is only for hilo_zigbee.cpp
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "esphome/core/log.h"

using std::max;
using std::min;

static inline uint32_t millis() { return esp_timer_get_time() / 1000; }
static inline void delay(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
static inline void delayMicroseconds(uint32_t us) { esp_rom_delay_us(us); }

// Collects text into lines for the ESPHome log. Only the Zigbee task uses it.
struct SerialShim {
  char line[200];
  size_t n = 0;
  void print(const char *s) {
    for (; *s; s++) {
      if (*s != '\n' && n < sizeof(line) - 1) { line[n++] = *s; continue; }
      if (*s != '\n') continue;
      line[n] = 0;
      n = 0;
      if (line[0]) ESP_LOGI("hilo", "%s", line);
    }
  }
  void println(const char *s = "") { print(s); print("\n"); }
  void printf(const char *f, ...) __attribute__((format(printf, 2, 3))) {
    char b[200];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    print(b);
  }
};
static SerialShim Serial;

struct EspShim { void restart() { esp_restart(); } };
static EspShim ESP;

// Same storage format as Arduino's Preferences, so an existing pairing is kept.
struct Preferences {
  nvs_handle_t h = 0;
  bool begin(const char *ns) { return nvs_open(ns, NVS_READWRITE, &h) == ESP_OK; }
  size_t putBytes(const char *k, const void *p, size_t n) { return nvs_set_blob(h, k, p, n) == ESP_OK && nvs_commit(h) == ESP_OK ? n : 0; }
  size_t getBytesLength(const char *k) { size_t n = 0; return nvs_get_blob(h, k, nullptr, &n) == ESP_OK ? n : 0; }
  size_t getBytes(const char *k, void *p, size_t n) { return nvs_get_blob(h, k, p, &n) == ESP_OK ? n : 0; }
  size_t putUInt(const char *k, uint32_t v) { return nvs_set_u32(h, k, v) == ESP_OK && nvs_commit(h) == ESP_OK ? 4 : 0; }
  uint32_t getUInt(const char *k, uint32_t d) { uint32_t v; return nvs_get_u32(h, k, &v) == ESP_OK ? v : d; }
  size_t putUShort(const char *k, uint16_t v) { return nvs_set_u16(h, k, v) == ESP_OK && nvs_commit(h) == ESP_OK ? 2 : 0; }
  uint16_t getUShort(const char *k, uint16_t d) { uint16_t v; return nvs_get_u16(h, k, &v) == ESP_OK ? v : d; }
  bool remove(const char *k) { return nvs_erase_key(h, k) == ESP_OK && nvs_commit(h) == ESP_OK; }
};
#endif  // HILO_ZIGBEE_IMPL
