#include "settings.h"
#include <string.h>
#include "nvs.h"
#include "esp_timer.h"

#define SETTINGS_VERSION 2
settings_t cfg;
static int64_t dirty_since = -1;

void settings_defaults(void) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.version = SETTINGS_VERSION;
    cfg.freq_mhz = 2250;
    cfg.gain = 40;
    cfg.k = 30;
    cfg.alarm_x10 = 10; /* > 1 Ereignis/s */
    cfg.alarm_s = 5;
    cfg.alarm_min = 3;
    cfg.bw_mhz = 67;
    cfg.lcd = LCD_AUTO;
    cfg.invert = -1;
    cfg.madctl = 0; /* 0 = nach Controller (lcd.c) */
    cfg.beep = 0;
    cfg.touch_swap = 0;
    cfg.tcal[0] = 300;
    cfg.tcal[1] = 3800;
    cfg.tcal[2] = 300;
    cfg.tcal[3] = 3800;
}

/* Einzelwerte außerhalb des Blobs: Erweiterungen ohne Formatwechsel. */
uint8_t settings_get_u8(const char *key, uint8_t def) {
    nvs_handle_t h;
    uint8_t v = def;
    if (nvs_open("melder", NVS_READONLY, &h) != ESP_OK) return def;
    if (nvs_get_u8(h, key, &v) != ESP_OK) v = def;
    nvs_close(h);
    return v;
}

bool settings_set_u8(const char *key, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open("melder", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, key, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

void settings_load(void) {
    settings_defaults();
    nvs_handle_t h;
    if (nvs_open("melder", NVS_READONLY, &h) != ESP_OK) return;
    settings_t s;
    size_t size = sizeof(s);
    if (nvs_get_blob(h, "cfg", &s, &size) == ESP_OK && size == sizeof(s) && s.version == SETTINGS_VERSION)
        cfg = s;
    nvs_close(h);
}

bool settings_save_now(void) {
    nvs_handle_t h;
    if (nvs_open("melder", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, "cfg", &cfg, sizeof(cfg)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    dirty_since = -1;
    return ok;
}

void settings_dirty(void) {
    dirty_since = esp_timer_get_time();
}

void settings_poll(int64_t now_us) {
    if (dirty_since >= 0 && now_us - dirty_since > 2000000) settings_save_now();
}
