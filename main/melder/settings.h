#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { LCD_AUTO = 0, LCD_ILI9341 = 1, LCD_ST7789 = 2 };

typedef struct {
    uint16_t version;
    uint16_t freq_mhz;      /* Empfangsfrequenz */
    uint8_t gain;           /* feste Verstärkung (Code) */
    uint8_t k;              /* Pulsschwelle: p > K * P0 */
    uint16_t alarm_x10;     /* Alarmschwelle Ereignisse/s (bezogen) * 10 */
    uint8_t alarm_s;        /* Fenster in s */
    uint8_t alarm_min;      /* Mindestzahl Ereignisse im Fenster */
    uint8_t bw_mhz;         /* Filterbandbreite, 0 = PHY-Vorgabe */
    uint8_t lcd;            /* LCD_AUTO / LCD_ILI9341 / LCD_ST7789 */
    int8_t invert;          /* -1 = nach Controller, 0/1 = fest */
    uint8_t madctl;         /* Speicherzugriff/Drehung */
    uint8_t beep;           /* Ton bei Alarm */
    uint8_t touch_swap;     /* Touch-Achsen tauschen */
    uint16_t tcal[4];       /* Touch roh: x_min, x_max, y_min, y_max */
} settings_t;

extern settings_t cfg;

void settings_load(void);
void settings_defaults(void);
/* Merkt eine Änderung vor; settings_poll() schreibt sie nach 2 s Ruhe. */
void settings_dirty(void);
void settings_poll(int64_t now_us);
bool settings_save_now(void);
uint8_t settings_get_u8(const char *key, uint8_t def);
bool settings_set_u8(const char *key, uint8_t v);
