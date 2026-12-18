/* Seiten "Melder", "Spektrum", "Protokoll", per Tippen umschaltbar.
 * Wird nur zwischen zwei Aufnahmen aufgerufen; jede SPI-Übertragung ist synchron. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "lcd.h"
#include "melder.h"
#include "melder_app.h"
#include "sdlog.h"
#include "settings.h"

static int page = PAGE_MELDER;
static bool full = true;
static zustand_t drawn_zustand = (zustand_t)-1;
static uint32_t drawn_log_seq = UINT32_MAX;
static int64_t next_spec_us;

static const char *const znames[] = {"LERNEN", "RUHIG", "IMPULSE", "ALARM"};
static uint16_t zcolor(zustand_t z) {
    switch (z) {
    case Z_RUHIG: return C_GREEN;
    case Z_IMPULSE: return C_YELLOW;
    case Z_ALARM: return C_RED;
    default: return C_CYAN;
    }
}

int ui_page(void) {
    return page;
}
void ui_set_page(int p) {
    page = (p % PAGE_COUNT + PAGE_COUNT) % PAGE_COUNT;
    full = true;
}
void ui_invalidate(void) {
    full = true;
}

/* ---------------- Melder ---------------- */
#define G_X 20
#define G_W 300
#define G_Y 112
#define G_H 108
#define G_DEC_LO (-1.0f) /* 0,1 /s */
#define G_DECS   4.0f    /* bis 1000 /s */

static int graph_y(float v) {
    float f = (log10f(v) - G_DEC_LO) / G_DECS;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return G_Y + G_H - 1 - (int)lrintf(f * (G_H - 1));
}

static void fmt_rate(char *s, size_t n, float r) {
    if (r < 0)
        snprintf(s, n, "--");
    else if (r < 10)
        snprintf(s, n, "%.2f", r);
    else if (r < 100)
        snprintf(s, n, "%.1f", r);
    else
        snprintf(s, n, "%.0f", r);
}

static void fmt_since(char *s, size_t n, int64_t now) {
    if (st.last_event_us < 0) {
        snprintf(s, n, "--");
        return;
    }
    unsigned t = (unsigned)((now - st.last_event_us) / 1000000);
    if (t < 3600)
        snprintf(s, n, "%u:%02u", t / 60, t % 60);
    else if (t < 360000)
        snprintf(s, n, "%uh%02um", t / 3600, (t / 60) % 60);
    else
        snprintf(s, n, ">99h");
}

static void melder_static(void) {
    lcd_fill(0, 24, LCD_W, LCD_H - 24, C_BLACK);
    lcd_text(4, 72, "Ereignisse/s (bezogen)", 1, C_GREY, C_BLACK);
    lcd_text(216, 28, "seit letztem", 1, C_GREY, C_BLACK);
    lcd_text(216, 58, "Spitze letztes", 1, C_GREY, C_BLACK);
    static const char *const lab[] = {"0.1", "1", "10", "100", "1k"};
    for (int d = 0; d <= 4; d++) {
        int y = graph_y(powf(10.0f, G_DEC_LO + d)) - 3;
        if (y > G_Y + G_H - 8) y = G_Y + G_H - 8;
        if (y < G_Y) y = G_Y;
        lcd_text_box(0, y, 19, lab[d], 1, C_GREY, C_BLACK, 2);
    }
    lcd_text(G_X, 224, "-10 min", 1, C_GREY, C_BLACK);
    lcd_text_box(G_X + G_W / 2 - 15, 224, 30, "-5", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(LCD_W - 40, 224, 40, "jetzt", 1, C_GREY, C_BLACK, 2);
}

static void draw_header(void) {
    uint16_t bg = zcolor(st.zustand);
    char a[48], b[48];
    lcd_text_box(0, 0, 96, znames[st.zustand], 2, C_BLACK, bg, 1);
    lcd_fill(0, 16, 96, 8, bg);
    snprintf(a, sizeof(a), "%u MHz  Verst. %u/%u  K %u", cfg.freq_mhz, cfg.gain, st.gain_max, cfg.k);
    snprintf(b, sizeof(b), "Abdeckung %u.%u %%  %s", st.cov_promille / 10, st.cov_promille % 10,
             st.sd_ok ? sdlog_file() : "keine SD");
    lcd_fill(96, 0, LCD_W - 96, 3, bg);
    lcd_text_box(98, 3, LCD_W - 98, a, 1, C_BLACK, bg, 0);
    lcd_text_box(98, 13, LCD_W - 98, b, 1, C_BLACK, bg, 0);
    lcd_fill(96, 21, LCD_W - 96, 3, bg);
    lcd_fill(96, 0, 2, 24, bg);
}

static void draw_graph(void) {
    int16_t top[G_W];
    uint16_t col[G_W];
    float alarm = cfg.alarm_x10 / 10.0f;
    for (int c = 0; c < G_W; c++) {
        unsigned i0 = (st.hist_pos + 2 * c) % HIST_N, i1 = (i0 + 1) % HIST_N;
        float v = st.hist[i0] > st.hist[i1] ? st.hist[i0] : st.hist[i1];
        if (v <= 0) {
            top[c] = G_Y + G_H; /* kein Balken */
            col[c] = 0;
        } else {
            int y = graph_y(v);
            if (y > G_Y + G_H - 2) y = G_Y + G_H - 2; /* sehr kleine Raten sichtbar halten */
            top[c] = y;
            col[c] = lcd_px(v > alarm ? C_RED : C_CYAN);
        }
    }
    int alarm_y = graph_y(alarm);
    bool grid[G_H];
    for (int r = 0; r < G_H; r++) grid[r] = false;
    for (int d = 0; d <= 4; d++) {
        int y = graph_y(powf(10.0f, G_DEC_LO + d)) - G_Y;
        if (y >= 0 && y < G_H) grid[y] = true;
    }
    size_t cap;
    uint16_t *buf = lcd_buffer(&cap);
    int rows_per = (int)(cap / G_W);
    uint16_t black = lcd_px(C_BLACK), dgrey = lcd_px(C_DGREY), red = lcd_px(C_RED);
    for (int r0 = 0; r0 < G_H; r0 += rows_per) {
        int rows = G_H - r0 < rows_per ? G_H - r0 : rows_per;
        for (int r = 0; r < rows; r++) {
            int y = G_Y + r0 + r;
            uint16_t base = grid[r0 + r] ? dgrey : black;
            bool aline = y == alarm_y;
            uint16_t *line = buf + r * G_W;
            for (int c = 0; c < G_W; c++) {
                if (y >= top[c])
                    line[c] = col[c];
                else if (aline && (c & 3) < 2)
                    line[c] = red;
                else
                    line[c] = c == 0 ? dgrey : base;
            }
        }
        lcd_blit(G_X, G_Y + r0, G_W, rows, buf);
    }
}

static void melder_dynamic(int64_t now) {
    char s[64];
    draw_header();
    fmt_rate(s, sizeof(s), st.zustand == Z_LERNEN ? -1 : st.rate);
    lcd_text_box(0, 28, 180, s, 5, st.zustand == Z_ALARM ? C_RED : C_WHITE, C_BLACK, 2);
    lcd_text(184, 52, "/s", 2, C_GREY, C_BLACK);
    fmt_since(s, sizeof(s), now);
    lcd_text_box(216, 38, 104, s, 2, C_WHITE, C_BLACK, 0);
    if (st.last_event_us >= 0)
        snprintf(s, sizeof(s), "%.1f dB", st.last_peak_db);
    else
        snprintf(s, sizeof(s), "--");
    lcd_text_box(216, 68, 104, s, 2, C_WHITE, C_BLACK, 0);
    snprintf(s, sizeof(s), "Ereign. %lu  Episoden %lu  Impulse %lu", (unsigned long)st.events,
             (unsigned long)st.episodes, (unsigned long)st.impulses);
    lcd_text_box(4, 88, LCD_W - 4, s, 1, C_WHITE, C_BLACK, 0);
    float rms = sqrtf(st.p0 / 2);
    snprintf(s, sizeof(s), "Funk %lu  Unklar %lu  Rauschen %.1f LSB", (unsigned long)st.funk,
             (unsigned long)st.unklar, rms);
    lcd_text_box(4, 98, LCD_W - 4, s, 1, C_GREY, C_BLACK, 0);
    draw_graph();
}

/* ---------------- Spektrum ---------------- */
#define FFT_N   256
#define FFT_SEG 16
#define S_X     32
#define S_Y     18
#define S_H     120
#define W_Y     140
#define W_H     48
#define B_Y     192
#define DB_LO   (-5.0f)
#define DB_HI   45.0f

static float fre[FFT_N], fim[FFT_N], win[FFT_N], tw_c[FFT_N / 2], tw_s[FFT_N / 2];
static float acc[FFT_N], maxhold[FFT_N];
static uint8_t bitrev[FFT_N];
static bool fft_ready;
static int wf_row;

static void fft_init(void) {
    for (int j = 0; j < FFT_N; j++) win[j] = 0.5f - 0.5f * cosf(2 * (float)M_PI * j / FFT_N);
    for (int j = 0; j < FFT_N / 2; j++) {
        tw_c[j] = cosf(2 * (float)M_PI * j / FFT_N);
        tw_s[j] = -sinf(2 * (float)M_PI * j / FFT_N);
    }
    for (int j = 0; j < FFT_N; j++) {
        unsigned r = 0;
        for (int b = 0; b < 8; b++)
            if (j & (1 << b)) r |= 1u << (7 - b);
        bitrev[j] = (uint8_t)r;
    }
    fft_ready = true;
}

static void fft_run(void) {
    for (int j = 0; j < FFT_N; j++) {
        int k = bitrev[j];
        if (k > j) {
            float t = fre[j];
            fre[j] = fre[k];
            fre[k] = t;
            t = fim[j];
            fim[j] = fim[k];
            fim[k] = t;
        }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        int half = len >> 1, step = FFT_N / len;
        for (int i = 0; i < FFT_N; i += len)
            for (int j = 0; j < half; j++) {
                float wr = tw_c[j * step], wi = tw_s[j * step];
                int a = i + j, b = a + half;
                float xr = fre[b] * wr - fim[b] * wi, xi = fre[b] * wi + fim[b] * wr;
                fre[b] = fre[a] - xr;
                fim[b] = fim[a] - xi;
                fre[a] += xr;
                fim[a] += xi;
            }
    }
}

void ui_spectrum_reset(void) {
    for (int j = 0; j < FFT_N; j++) maxhold[j] = DB_LO;
}

static int spec_y(float db) {
    float f = (db - DB_LO) / (DB_HI - DB_LO);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return S_Y + S_H - 1 - (int)lrintf(f * (S_H - 1));
}

static uint16_t heat(float db) {
    float f = db / 40.0f;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    /* schwarz -> blau -> cyan -> gelb -> rot */
    int r, g, b;
    if (f < 0.25f) {
        r = 0, g = 0, b = (int)(f * 4 * 31);
    } else if (f < 0.5f) {
        r = 0, g = (int)((f - 0.25f) * 4 * 63), b = 31;
    } else if (f < 0.75f) {
        r = (int)((f - 0.5f) * 4 * 31), g = 63, b = (int)((0.75f - f) * 4 * 31);
    } else {
        r = 31, g = (int)((1.0f - f) * 4 * 63), b = 0;
    }
    return (uint16_t)(r << 11 | g << 5 | b);
}

static const char *const btn[] = {"F-5", "F+5", "G-", "G+", "Lern", ">>"};

static void spectrum_static(void) {
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    static const int lab_db[] = {0, 20, 40};
    for (int j = 0; j < 3; j++) {
        char s[8];
        snprintf(s, sizeof(s), "%+d", lab_db[j]);
        lcd_text_box(0, spec_y((float)lab_db[j]) - 3, 28, s, 1, C_GREY, C_BLACK, 2);
    }
    lcd_text_box(288, S_Y, 32, "dB", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(288, S_Y + 10, 32, "über", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(288, S_Y + 20, 32, "Rau.", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(0, W_Y, 30, "-40", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(288, W_Y, 32, "+40", 1, C_GREY, C_BLACK, 1);
    lcd_text_box(288, W_Y + 10, 32, "MHz", 1, C_GREY, C_BLACK, 1);
    int bw = LCD_W / 6;
    for (int j = 0; j < 6; j++) {
        int x = j * bw, w = j == 5 ? LCD_W - x : bw;
        lcd_fill(x, B_Y, w, LCD_H - B_Y, C_DGREY);
        lcd_fill(x, B_Y, 1, LCD_H - B_Y, C_BLACK);
        lcd_text_box(x + 2, B_Y + 16, w - 4, btn[j], 2, C_WHITE, C_DGREY, 1);
    }
    wf_row = 0;
}

static void spectrum_header(void) {
    char a[40], b[40];
    snprintf(a, sizeof(a), "%u MHz G%u", cfg.freq_mhz, cfg.gain);
    lcd_text_box(0, 0, 170, a, 2, C_WHITE, C_BLACK, 0);
    snprintf(b, sizeof(b), "Rausch %.1f LSB", sqrtf(st.p0 / 2));
    lcd_text_box(170, 0, 150, b, 1, C_GREY, C_BLACK, 2);
    snprintf(b, sizeof(b), "Abd. %u.%u%% %s", st.cov_promille / 10, st.cov_promille % 10, znames[st.zustand]);
    lcd_text_box(170, 8, 150, b, 1, zcolor(st.zustand), C_BLACK, 2);
}

static void spectrum_update(const uint32_t *w, unsigned n) {
    if (!fft_ready) fft_init();
    for (int j = 0; j < FFT_N; j++) acc[j] = 0;
    unsigned stride = (n - FFT_N) / (FFT_SEG - 1);
    int64_t si = 0, sq = 0;
    for (unsigned s = 0; s < FFT_SEG; s++)
        for (unsigned j = 0; j < FFT_N; j++) {
            si += iq_i(w[s * stride + j]);
            sq += iq_q(w[s * stride + j]);
        }
    float dci = (float)si / (FFT_SEG * FFT_N), dcq = (float)sq / (FFT_SEG * FFT_N);
    for (unsigned s = 0; s < FFT_SEG; s++) {
        const uint32_t *p = w + s * stride;
        for (int j = 0; j < FFT_N; j++) {
            fre[j] = (iq_i(p[j]) - dci) * win[j];
            fim[j] = (iq_q(p[j]) - dcq) * win[j];
        }
        fft_run();
        for (int j = 0; j < FFT_N; j++) acc[j] += fre[j] * fre[j] + fim[j] * fim[j];
    }
    /* Rauschbezug: E|X|^2 = P0 * Summe(w^2) = P0 * N * 3/8 (Hann) */
    float ref = (st.p0 > 0 ? st.p0 : 1.0f) * FFT_N * 0.375f * FFT_SEG;
    float db[FFT_N];
    for (int k = 0; k < FFT_N; k++) {
        int x = (k + FFT_N / 2) % FFT_N; /* Mitte = Empfangsfrequenz */
        db[x] = 10.0f * log10f(acc[k] / ref + 1e-6f);
        if (db[x] > maxhold[x]) maxhold[x] = db[x];
    }
    size_t cap;
    uint16_t *buf = lcd_buffer(&cap);
    int rows_per = (int)(cap / FFT_N);
    int ytop[FFT_N], ymax[FFT_N];
    for (int x = 0; x < FFT_N; x++) {
        ytop[x] = spec_y(db[x]);
        ymax[x] = spec_y(maxhold[x]);
    }
    uint16_t black = lcd_px(C_BLACK), grid = lcd_px(C_DGREY), bar = lcd_px(C_CYAN), mh = lcd_px(C_YELLOW);
    int g0 = spec_y(0), g20 = spec_y(20), g40 = spec_y(40);
    for (int r0 = 0; r0 < S_H; r0 += rows_per) {
        int rows = S_H - r0 < rows_per ? S_H - r0 : rows_per;
        for (int r = 0; r < rows; r++) {
            int y = S_Y + r0 + r;
            uint16_t base = (y == g0 || y == g20 || y == g40) ? grid : black;
            uint16_t *line = buf + r * FFT_N;
            for (int x = 0; x < FFT_N; x++) {
                uint16_t v = x == FFT_N / 2 ? grid : base;
                if (y >= ytop[x]) v = bar;
                if (y == ymax[x]) v = mh;
                line[x] = v;
            }
        }
        lcd_blit(S_X, S_Y + r0, FFT_N, rows, buf);
    }
    /* Wasserfall: eine neue Zeile je Aktualisierung, umlaufend, weiße Markierung darunter */
    for (int x = 0; x < FFT_N; x++) buf[x] = lcd_px(heat(db[x]));
    lcd_blit(S_X, W_Y + wf_row, FFT_N, 1, buf);
    wf_row = (wf_row + 1) % W_H;
    for (int x = 0; x < FFT_N; x++) buf[x] = lcd_px(C_WHITE);
    lcd_blit(S_X, W_Y + wf_row, FFT_N, 1, buf);
}

/* ---------------- Protokoll ---------------- */
static void protokoll_draw(void) {
    char s[64];
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    lcd_text(0, 0, "Protokoll", 2, C_WHITE, C_BLACK);
    snprintf(s, sizeof(s), "Ereign. %lu Episoden %lu", (unsigned long)st.events, (unsigned long)st.episodes);
    lcd_text_box(120, 4, 200, s, 1, C_GREY, C_BLACK, 2);
    lcd_text(0, 20, "  Nr     t[s]  Spitze  Breite Imp Ü  Epis.", 1, C_CYAN, C_BLACK);
    for (unsigned j = 0; j < st.log_count && j < LOG_N; j++) {
        unsigned idx = (st.log_pos + LOG_N - 1 - j) % LOG_N;
        const event_t *e = &st.log[idx];
        snprintf(s, sizeof(s), "%4lu %8.2f %5.1fdB %5u %4u %s %6lu", (unsigned long)(st.log_seq - j),
                 e->t_us / 1e6, e->peak_db, e->width, e->impulse, e->overflow ? "J" : "-",
                 (unsigned long)e->episode);
        lcd_text(0, 32 + (int)j * 10, s, 1, e->overflow ? C_ORANGE : C_WHITE, C_BLACK);
    }
    if (!st.log_count) lcd_text(0, 40, "noch keine Ereignisse", 1, C_GREY, C_BLACK);
    lcd_text_box(0, LCD_H - 8, LCD_W, "Tippen: nächste Seite", 1, C_DGREY, C_BLACK, 2);
}

/* ---------------- gemeinsam ---------------- */
void ui_init(void) {
    ui_spectrum_reset();
    full = true;
}

void ui_tick(const uint32_t *words, unsigned n, int64_t now, bool second) {
    bool zchange = st.zustand != drawn_zustand;
    switch (page) {
    case PAGE_MELDER:
        if (full) {
            melder_static();
            full = false;
            second = true;
        }
        if (second || zchange) melder_dynamic(now);
        break;
    case PAGE_SPEKTRUM:
        if (full) {
            spectrum_static();
            full = false;
            second = true;
        }
        if (second || zchange) spectrum_header();
        if (now >= next_spec_us && words) {
            spectrum_update(words, n);
            next_spec_us = now + 150000;
        }
        break;
    case PAGE_PROTOKOLL:
        if (full || (second && st.log_seq != drawn_log_seq)) {
            protokoll_draw();
            drawn_log_seq = st.log_seq;
            full = false;
        }
        break;
    }
    drawn_zustand = st.zustand;
}

ui_action_t ui_touch(int x, int y) {
    if (page != PAGE_SPEKTRUM) return ACT_NEXT_PAGE;
    if (y >= B_Y) {
        static const ui_action_t map[] = {ACT_FREQ_DOWN, ACT_FREQ_UP, ACT_GAIN_DOWN,
                                          ACT_GAIN_UP,   ACT_LEARN,   ACT_NEXT_PAGE};
        int b = x / (LCD_W / 6);
        if (b > 5) b = 5;
        return map[b];
    }
    if (y >= S_Y && y < S_Y + S_H) return ACT_MAXHOLD_RESET;
    return ACT_NONE;
}
