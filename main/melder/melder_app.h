#pragma once
#include <stdbool.h>
#include <stdint.h>

#define HIST_N 600 /* 10 min Sekundenwerte */
#define LOG_N  20

typedef enum { Z_LERNEN = 0, Z_RUHIG, Z_IMPULSE, Z_ALARM } zustand_t;

typedef struct {
    int64_t t_us;
    float peak_db;
    uint16_t width;
    uint16_t impulse;
    uint8_t overflow;
    uint32_t episode;
} event_t;

typedef struct {
    zustand_t zustand;
    float p0;            /* Rauschleistung (LSB^2), Median */
    float p0_spread_db;  /* robuste Streuung der Schnappschuss-Mittel */
    float rate;          /* bezogene Ereignisrate im Alarmfenster [1/s] */
    unsigned cov_promille;
    unsigned snaps_last_s;
    int64_t last_event_us; /* -1: noch keins */
    float last_peak_db;
    uint32_t events, episodes, impulses, unklar, funk;
    uint32_t capture_errors, dropped;
    float hist[HIST_N]; /* bezogene Rate je Sekunde, <0 = keine Beobachtung */
    unsigned hist_pos;  /* nächste Schreibstelle */
    event_t log[LOG_N];
    unsigned log_pos, log_count;
    uint32_t log_seq;   /* erhöht sich bei jedem Eintrag */
    unsigned gain_max;
    bool sd_ok;
} melder_state_t;

extern melder_state_t st;

/* Aktionen aus der Oberfläche */
typedef enum {
    ACT_NONE = 0,
    ACT_NEXT_PAGE,
    ACT_FREQ_DOWN,
    ACT_FREQ_UP,
    ACT_GAIN_DOWN,
    ACT_GAIN_UP,
    ACT_LEARN,
    ACT_MAXHOLD_RESET,
} ui_action_t;

enum { PAGE_MELDER = 0, PAGE_SPEKTRUM = 1, PAGE_PROTOKOLL = 2, PAGE_COUNT = 3 };

void ui_init(void);
int ui_page(void);
void ui_set_page(int page);
void ui_invalidate(void);
/* Nach jeder Aufnahme (words noch gültig). second: Sekundenwechsel. */
void ui_tick(const uint32_t *words, unsigned n, int64_t now_us, bool second);
ui_action_t ui_touch(int x, int y);
void ui_spectrum_reset(void);
