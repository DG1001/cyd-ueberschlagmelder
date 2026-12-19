/* Überschlagmelder: Hauptschleife, Rauschboden, Ereignisse/Alarm, CSV, serielle Befehle.
 * Streng abwechselnd: Aufnahme -> Auswertung -> ggf. Zeichnen/SD/Touch.
 * Kein SPI, keine SD während einer Aufnahme. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "detect.h"
#include "lcd.h"
#include "melder.h"
#include "melder_app.h"
#include "sdlog.h"
#include "settings.h"
#include "touch.h"

#define FW_VERSION "0.1"
#define PIN_LED_R  4
#define PIN_LED_G  16
#define PIN_LED_B  17
#define PIN_SPK    26
#define FREQ_MIN   1800
#define FREQ_MAX   2800

melder_state_t st;

/* ---------------- serielle Ausgabe (nie blockierend) ---------------- */
#define OUT_SZ 8192
static char out_ring[OUT_SZ];
static volatile unsigned out_head, out_tail;

static void out_put(const char *s, size_t len, bool sd) {
    if (sd) sdlog_write(s, len);
    unsigned head = out_head, tail = out_tail;
    unsigned used = (head - tail) & (OUT_SZ - 1);
    if (len >= OUT_SZ - 1 - used) {
        st.dropped++;
        return;
    }
    for (size_t j = 0; j < len; j++) out_ring[(head + j) & (OUT_SZ - 1)] = s[j];
    out_head = (head + len) & (OUT_SZ - 1);
}

static void outf(bool sd, const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) out_put(line, n < (int)sizeof(line) ? (size_t)n : sizeof(line) - 1, sd);
}

static void out_drain(void) {
    while (out_tail != out_head) {
        unsigned tail = out_tail, head = out_head;
        unsigned chunk = head > tail ? head - tail : OUT_SZ - tail;
        int k = uart_tx_chars(UART_NUM_0, out_ring + tail, chunk > 128 ? 128 : chunk);
        if (k <= 0) break;
        out_tail = (tail + (unsigned)k) & (OUT_SZ - 1);
    }
}

static void out_flush_blocking(void) {
    int64_t until = esp_timer_get_time() + 500000;
    while (out_tail != out_head && esp_timer_get_time() < until) {
        out_drain();
        vTaskDelay(1);
    }
}

/* ---------------- LED / Ton ---------------- */
static void led(bool r, bool g, bool b) {
    gpio_set_level(PIN_LED_R, !r);
    gpio_set_level(PIN_LED_G, !g);
    gpio_set_level(PIN_LED_B, !b);
}

static void led_zustand(void) {
    switch (st.zustand) {
    case Z_RUHIG: led(0, 1, 0); break;
    case Z_IMPULSE: led(1, 1, 0); break;
    case Z_ALARM: led(1, 0, 0); break;
    default: led(0, 0, 1); break;
    }
}

static void beep(void) {
    for (int j = 0; j < 160; j++) { /* 2 kHz, 80 ms */
        gpio_set_level(PIN_SPK, j & 1);
        esp_rom_delay_us(250);
    }
    gpio_set_level(PIN_SPK, 0);
}

/* ---------------- Rauschboden ---------------- */
#define LEARN_US   2000000
#define LEARN_MAX  256
#define RING_N     64
#define PUSH_US    250000
#define STALE_US   30000000
static float learn_vals[LEARN_MAX];
static unsigned learn_n, learn_count;
static int64_t learn_until;
static float ring[RING_N];
static unsigned ring_pos;
static int64_t next_push, last_clean;
static uint32_t thr, thr_hold;

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static float median(const float *v, unsigned n, float *tmp) {
    if (!n) return 0;
    memcpy(tmp, v, n * sizeof(float));
    qsort(tmp, n, sizeof(float), cmp_float);
    return n & 1 ? tmp[n / 2] : 0.5f * (tmp[n / 2 - 1] + tmp[n / 2]);
}

static void update_thresholds(void) {
    float t = cfg.k * st.p0;
    if (t < 4) t = 4;
    if (t > 4.0e9f) t = 4.0e9f;
    thr = (uint32_t)t;
    float h = st.p0 * 8;
    if (h > t) h = t;
    if (h < t / 4) h = t / 4;
    thr_hold = (uint32_t)h;
}

static void update_p0_from_ring(void) {
    float tmp[RING_N], dev[RING_N];
    st.p0 = median(ring, RING_N, tmp);
    for (unsigned j = 0; j < RING_N; j++) dev[j] = fabsf(10.0f * log10f(ring[j] / st.p0 + 1e-9f));
    st.p0_spread_db = median(dev, RING_N, tmp) * 1.4826f;
    update_thresholds();
}

static void start_learning(int64_t now, const char *why) {
    st.zustand = Z_LERNEN;
    learn_n = learn_count = 0;
    learn_until = now + LEARN_US;
    led_zustand();
    outf(true, "# lerne Rauschen (%s)\n", why);
}

static void finish_learning(int64_t now) {
    float tmp[LEARN_MAX];
    float p0 = median(learn_vals, learn_n, tmp);
    if (p0 < 0.01f) p0 = 0.01f;
    for (unsigned j = 0; j < RING_N; j++) ring[j] = p0;
    ring_pos = 0;
    st.p0 = p0;
    float dev[LEARN_MAX];
    for (unsigned j = 0; j < learn_n; j++) dev[j] = fabsf(10.0f * log10f(learn_vals[j] / p0 + 1e-9f));
    st.p0_spread_db = median(dev, learn_n, tmp) * 1.4826f;
    update_thresholds();
    next_push = now + PUSH_US;
    last_clean = now;
    st.zustand = Z_RUHIG;
    led_zustand();
    outf(true, "# Rauschen gelernt: P0=%.2f LSB^2 (%.2f LSB rms), Streuung %.2f dB, Schwelle %lu/%lu\n", p0,
         sqrtf(p0 / 2), st.p0_spread_db, (unsigned long)thr, (unsigned long)thr_hold);
}

/* ---------------- Funk / Einstellungen ---------------- */
static void header_lines(void) {
    outf(true, "# Ueberschlagmelder %s, esp-sdr esp32, LCD %s (%s), SD %s\n", FW_VERSION, lcd_name(),
         lcd_id_text(), st.sd_ok ? sdlog_file() : "nein");
    outf(true, "# freq=%u MHz gain=%u/%u K=%u bw=%u MHz alarm>%.1f/s ueber %us min %u minw=%u\n", cfg.freq_mhz,
         cfg.gain, st.gain_max, cfg.k, cfg.bw_mhz, cfg.alarm_x10 / 10.0, cfg.alarm_s, cfg.alarm_min,
         detect_min_width);
    outf(true, "# E: t_us,freq_mhz,gain,spitze_db,breite,impulse,uebersteuert,abdeckung_promille\n");
    outf(true, "# S: S,t_us,freq_mhz,gain,p0,rausch_lsb,abdeckung_promille,schnappschuesse,impulse,unklar,"
               "funk,ereignisse,episoden_gesamt,rate_bezogen,zustand,verworfen,aufnahmefehler,erhoeht_promille,nadeln\n");
}

static void apply_radio(bool retune, const char *why) {
    if (cfg.gain > st.gain_max) cfg.gain = st.gain_max;
    sdr_set_filter(sdr_bandwidth_to_dcap(cfg.bw_mhz));
    sdr_set_gain(cfg.gain);
    if (retune) sdr_set_frequency(cfg.freq_mhz);
    ui_spectrum_reset();
    start_learning(esp_timer_get_time(), why);
    outf(true, "# freq=%u MHz gain=%u K=%u bw=%u MHz\n", cfg.freq_mhz, cfg.gain, cfg.k, cfg.bw_mhz);
}

/* Mittlere Rauschleistung über einige Schnappschüsse (Median), ohne Detektion. */
static float measure_p(unsigned snaps) {
    float v[16], tmp[16];
    unsigned n = 0;
    snap_result_t r;
    if (snaps > 16) snaps = 16;
    for (unsigned j = 0; j < snaps; j++) {
        const uint32_t *w;
        if (!sdr_acquire(SDR_SNAP_N, &w, NULL)) continue;
        detect_snapshot(w, SDR_SNAP_N, 0, 0, &r);
        v[n++] = r.mean_p;
    }
    return median(v, n, tmp);
}

static void autogain(float target_rms, bool table) {
    float target = 2 * target_rms * target_rms;
    float best_err = 1e9f;
    unsigned best = cfg.gain;
    for (unsigned code = 0; code <= st.gain_max; code++) {
        sdr_set_gain(code);
        float p = measure_p(4);
        float err = fabsf(10.0f * log10f((p + 1e-3f) / target));
        if (table) outf(false, "# gain %3u: P=%.2f rms=%.2f LSB\n", code, p, sqrtf(p / 2));
        if (err < best_err) best_err = err, best = code;
        if (table) out_drain();
    }
    cfg.gain = best;
    settings_dirty();
    outf(true, "# AUTOGAIN Ziel %.1f LSB rms -> gain %u (Abweichung %.1f dB)\n", target_rms, best, best_err);
    apply_radio(false, "Verstärkung");
}

/* Ruhige Frequenz suchen: je Frequenz Rauschen und Impulsrate. */
static void scan(unsigned f0, unsigned f1, unsigned step) {
    snap_result_t r;
    outf(true, "# SCAN f_mhz,p0,rausch_lsb,impulse_je_s_bezogen,unklar_je_s,funk_je_s\n");
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    lcd_text(0, 0, "Frequenzsuche (Impulse/s)", 2, C_WHITE, C_BLACK);
    int x = 0;
    unsigned nf = (f1 - f0) / step + 1, bw = nf ? LCD_W / nf : 1;
    if (bw < 1) bw = 1;
    for (unsigned f = f0; f <= f1; f += step) {
        sdr_set_frequency(f);
        float p0 = measure_p(8);
        unsigned imp = 0, unk = 0, funk = 0, snaps = 0;
        for (unsigned j = 0; j < 300; j++) {
            const uint32_t *w;
            if (!sdr_acquire(SDR_SNAP_N, &w, NULL)) continue;
            detect_snapshot(w, SDR_SNAP_N, p0, cfg.k, &r);
            imp += r.impulse;
            unk += r.unklar;
            funk += r.funk;
            snaps++;
        }
        double obs = snaps * (SDR_SNAP_N / (double)SDR_RATE_HZ);
        double ri = obs > 0 ? imp / obs : 0;
        outf(true, "# SCAN %u,%.1f,%.2f,%.0f,%.0f,%.0f\n", f, p0, sqrtf(p0 / 2), ri, obs > 0 ? unk / obs : 0,
             obs > 0 ? funk / obs : 0);
        out_drain();
        /* Balken: log10(Impulse/s + 1), 0..5 Dekaden auf 180 px */
        int hgt = (int)(log10(ri + 1) * 36);
        if (hgt > 180) hgt = 180;
        uint16_t c = ri < 10 ? C_GREEN : ri < 1000 ? C_YELLOW : C_RED;
        lcd_fill(x, 220 - hgt, (int)bw, hgt, c);
        if ((f - f0) % 100 == 0) {
            char s[8];
            snprintf(s, sizeof(s), "%u", f);
            lcd_text(x, 224, s, 1, C_GREY, C_BLACK);
        }
        x += (int)bw;
    }
    sdr_set_frequency(cfg.freq_mhz);
    outf(true, "# SCAN fertig, zurück auf %u MHz\n", cfg.freq_mhz);
    vTaskDelay(pdMS_TO_TICKS(8000)); /* Ergebnis auf dem Display stehen lassen */
    ui_invalidate();
}

/* A2: Rauschboden mit/ohne Displayaktivität zwischen den Aufnahmen. */
static void test_a2(void) {
    float v[2][100], tmp[100];
    unsigned runs[2] = {0, 0}, imp[2] = {0, 0};
    snap_result_t r;
    for (int phase = 0; phase < 2; phase++) {
        for (int j = 0; j < 100; j++) {
            const uint32_t *w;
            if (!sdr_acquire(SDR_SNAP_N, &w, NULL)) {
                v[phase][j] = v[phase][j ? j - 1 : 0];
                continue;
            }
            detect_snapshot(w, SDR_SNAP_N, st.p0, cfg.k, &r);
            v[phase][j] = r.mean_p;
            runs[phase] += r.runs;
            imp[phase] += r.impulse;
            if (phase == 1) lcd_fill(0, 0, LCD_W, LCD_H, (j & 1) ? C_WHITE : C_BLUE);
        }
    }
    float a = median(v[0], 100, tmp), b = median(v[1], 100, tmp);
    outf(true, "# A2 Display aus: P=%.2f Laeufe %u Impulse %u | Display aktiv: P=%.2f Laeufe %u Impulse %u | "
               "Differenz %.2f dB\n",
         a, runs[0], imp[0], b, runs[1], imp[1], 10.0f * log10f(b / a));
    ui_invalidate();
}

/* Touch-Kalibrierung am Gerät: vier Zielkreuze, Achsentausch und Skalierung selbst bestimmen. */
static bool touch_wait_point(int *rx, int *ry, int64_t timeout_us) {
    int64_t until = esp_timer_get_time() + timeout_us;
    while (esp_timer_get_time() < until) {
        int x, y, z, sx = 0, sy = 0, n = 0;
        while (n < 6 && touch_read_raw(&x, &y, &z)) {
            if (n >= 2) sx += x, sy += y; /* erste Werte beim Aufsetzen verwerfen */
            n++;
            vTaskDelay(pdMS_TO_TICKS(30));
        }
        if (n == 6) {
            *rx = sx / 4;
            *ry = sy / 4;
            int64_t rel = esp_timer_get_time();
            while (esp_timer_get_time() - rel < 300000) { /* loslassen abwarten */
                if (touch_read_raw(&x, &y, &z)) rel = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

static void draw_cross(int x, int y, uint16_t c) {
    lcd_fill(x - 10, y, 21, 1, c);
    lcd_fill(x, y - 10, 1, 21, c);
    lcd_fill(x - 2, y - 2, 5, 5, c);
}

static void touch_calibrate(void) {
    static const int px[4] = {20, 300, 300, 20}, py[4] = {20, 20, 220, 220};
    int rx[4], ry[4];
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    lcd_text_box(0, 100, LCD_W, "Touch kalibrieren", 2, C_WHITE, C_BLACK, 1);
    lcd_text_box(0, 124, LCD_W, "Kreuz antippen und kurz halten", 1, C_GREY, C_BLACK, 1);
    for (int j = 0; j < 4; j++) {
        draw_cross(px[j], py[j], C_YELLOW);
        if (!touch_wait_point(&rx[j], &ry[j], 30000000)) {
            outf(true, "# Touch-Kalibrierung abgebrochen (keine Berührung)\n");
            ui_invalidate();
            return;
        }
        draw_cross(px[j], py[j], C_DGREY);
        outf(false, "# TCAL Punkt %d (%d,%d): roh %d %d\n", j + 1, px[j], py[j], rx[j], ry[j]);
        out_drain();
    }
    /* Welche Rohachse folgt der Bildschirm-x-Achse? */
    int dxx = abs((rx[1] + rx[2]) - (rx[0] + rx[3])), dyx = abs((ry[1] + ry[2]) - (ry[0] + ry[3]));
    bool swap = dyx > dxx;
    int a[4], b[4];
    for (int j = 0; j < 4; j++) {
        a[j] = swap ? ry[j] : rx[j];
        b[j] = swap ? rx[j] : ry[j];
    }
    float aL = (a[0] + a[3]) / 2.0f, aR = (a[1] + a[2]) / 2.0f;
    float bT = (b[0] + b[1]) / 2.0f, bB = (b[2] + b[3]) / 2.0f;
    float kx = (aR - aL) / 280.0f, ky = (bB - bT) / 200.0f;
    float v[4] = {aL - 20 * kx, aR + 20 * kx, bT - 20 * ky, bB + 20 * ky};
    for (int j = 0; j < 4; j++) {
        if (v[j] < 0) v[j] = 0;
        if (v[j] > 4095) v[j] = 4095;
        cfg.tcal[j] = (uint16_t)lrintf(v[j]);
    }
    cfg.touch_swap = swap;
    settings_save_now();
    outf(true, "# Touch kalibriert: M TCAL %u %u %u %u %u\n", cfg.tcal[0], cfg.tcal[1], cfg.tcal[2], cfg.tcal[3],
         cfg.touch_swap);
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    lcd_text_box(0, 100, LCD_W, "Kalibriert. Test: tippen", 2, C_GREEN, C_BLACK, 1);
    lcd_text_box(0, 124, LCD_W, "(10 s, Punkte erscheinen am Finger)", 1, C_GREY, C_BLACK, 1);
    int64_t until = esp_timer_get_time() + 10000000;
    while (esp_timer_get_time() < until) {
        int x, y, z;
        if (touch_read_raw(&x, &y, &z)) {
            if (cfg.touch_swap) {
                int t = x;
                x = y;
                y = t;
            }
            int sx = (x - cfg.tcal[0]) * LCD_W / (cfg.tcal[1] - cfg.tcal[0]);
            int sy = (y - cfg.tcal[2]) * LCD_H / (cfg.tcal[3] - cfg.tcal[2]);
            lcd_fill(sx - 2, sy - 2, 5, 5, C_CYAN);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ui_invalidate();
}

/* ---------------- Ereignisse / Sekundentakt ---------------- */
#define WIN_N 60
static struct {
    uint32_t snaps, impulse, unklar, funk, events, elev, nadel;
} sec;
static struct {
    uint16_t events;
    uint16_t snaps;
} win[WIN_N];
static unsigned win_pos;
static int64_t sec_start, alarm_until = -1;
static snap_result_t last_imp;
static bool have_last_imp;
static bool touch_debug;
static bool csv_events = true; /* M CSV 0: Ereigniszeilen unterdrücken (Diagnose Eigenstörung) */
/* Laufzeitmessung je Abschnitt der Hauptschleife (M PROF) */
enum { PR_ACQ, PR_DET, PR_UI, PR_REST, PR_N };
static uint64_t prof[PR_N];
static uint32_t prof_loops;
static bool prof_on;

static void set_zustand(zustand_t z, int64_t now) {
    if (z == st.zustand) return;
    zustand_t old = st.zustand;
    st.zustand = z;
    led_zustand();
    if (z == Z_ALARM) {
        outf(true, "# ALARM %lld rate=%.2f/s\n", (long long)now, st.rate);
        if (cfg.beep) beep();
    } else if (old == Z_ALARM) {
        outf(true, "# Alarm Ende %lld\n", (long long)now);
    }
}

static zustand_t current_zustand(int64_t now) {
    if (st.zustand == Z_LERNEN) return Z_LERNEN;
    if (alarm_until >= 0 && now < alarm_until) return Z_ALARM;
    if (st.last_event_us >= 0 && now - st.last_event_us < 10000000) return Z_IMPULSE;
    return Z_RUHIG;
}

static void on_snapshot(const snap_result_t *r, int64_t t_cap) {
    sec.snaps++;
    if (r->local_p > 2 * st.p0) sec.elev++;
    sec.nadel += r->nadel;
    sec.impulse += r->impulse;
    sec.unklar += r->unklar;
    sec.funk += r->funk;
    st.impulses += r->impulse;
    st.unklar += r->unklar;
    st.funk += r->funk;
    if (!r->runs) {
        last_clean = t_cap;
        if (t_cap >= next_push) {
            ring[ring_pos] = r->mean_p;
            ring_pos = (ring_pos + 1) % RING_N;
            update_p0_from_ring();
            next_push = t_cap + PUSH_US;
        }
    } else if (t_cap - last_clean > STALE_US) {
        start_learning(t_cap, "30 s kein ruhiger Schnappschuss");
        return;
    }
    if (!r->impulse) return;
    sec.events++;
    st.events++;
    /* Spitze in dB über dem Pegel, gegen den auch geschaltet wurde */
    float pk = 10.0f * log10f((float)r->imp_peak / (r->local_p > st.p0 ? r->local_p : st.p0));
    if (st.last_event_us < 0 || t_cap - st.last_event_us > 50000) st.episodes++;
    st.last_event_us = t_cap;
    st.last_peak_db = pk;
    event_t *e = &st.log[st.log_pos];
    e->t_us = t_cap;
    e->peak_db = pk;
    e->width = (uint16_t)r->imp_width;
    e->impulse = (uint16_t)r->impulse;
    e->overflow = r->imp_overflow;
    e->episode = st.episodes;
    st.log_pos = (st.log_pos + 1) % LOG_N;
    if (st.log_count < LOG_N) st.log_count++;
    st.log_seq++;
    last_imp = *r;
    have_last_imp = true;
    if (csv_events)
        outf(true, "%lld,%u,%u,%.1f,%u,%u,%u,%u\n", (long long)t_cap, cfg.freq_mhz, cfg.gain, pk, r->imp_width,
             r->impulse, r->imp_overflow ? 1 : 0, st.cov_promille);
    if (r->imp_overflow) alarm_until = t_cap + 5000000;
    set_zustand(current_zustand(t_cap), t_cap);
}

static void second_tick(int64_t now) {
    int64_t elapsed = now - sec_start;
    double observed_s = sec.snaps * (SDR_SNAP_N / (double)SDR_RATE_HZ);
    st.cov_promille = elapsed > 0 ? (unsigned)(observed_s * 1e9 / elapsed + 0.5) : 0;
    st.snaps_last_s = sec.snaps;
    bool learning = st.zustand == Z_LERNEN;
    st.hist[st.hist_pos] = (learning || !sec.snaps) ? -1.0f : (float)(sec.events / observed_s);
    st.hist_pos = (st.hist_pos + 1) % HIST_N;
    win[win_pos].events = sec.events > 65535 ? 65535 : (uint16_t)sec.events;
    win[win_pos].snaps = learning ? 0 : (sec.snaps > 65535 ? 65535 : (uint16_t)sec.snaps);
    win_pos = (win_pos + 1) % WIN_N;
    unsigned span = cfg.alarm_s < 1 ? 1 : cfg.alarm_s > WIN_N ? WIN_N : cfg.alarm_s;
    uint32_t E = 0, S = 0;
    for (unsigned j = 1; j <= span; j++) {
        unsigned i = (win_pos + WIN_N - j) % WIN_N;
        E += win[i].events;
        S += win[i].snaps;
    }
    double O = S * (SDR_SNAP_N / (double)SDR_RATE_HZ);
    st.rate = O > 0 ? (float)(E / O) : 0;
    if (!learning && st.rate > cfg.alarm_x10 / 10.0f && E >= cfg.alarm_min) alarm_until = now + 5000000;
    set_zustand(current_zustand(now), now);

    static const char *const zn[] = {"lernen", "ruhig", "impulse", "alarm"};
    outf(true, "S,%lld,%u,%u,%.2f,%.2f,%u,%lu,%lu,%lu,%lu,%lu,%lu,%.3f,%s,%lu,%lu,%lu,%lu\n", (long long)now,
         cfg.freq_mhz, cfg.gain, st.p0, sqrtf(st.p0 / 2), st.cov_promille, (unsigned long)sec.snaps,
         (unsigned long)sec.impulse, (unsigned long)sec.unklar, (unsigned long)sec.funk, (unsigned long)sec.events,
         (unsigned long)st.episodes, st.rate, zn[st.zustand], (unsigned long)st.dropped,
         (unsigned long)st.capture_errors, sec.snaps ? (unsigned long)(sec.elev * 1000ul / sec.snaps) : 0ul,
         (unsigned long)sec.nadel);
    if (prof_on && prof_loops) {
        outf(false, "# PROF us/Durchlauf: Aufnahme %.0f Auswertung %.0f Anzeige %.0f Rest %.0f (%lu Durchl.)\n",
             (double)prof[PR_ACQ] / prof_loops, (double)prof[PR_DET] / prof_loops, (double)prof[PR_UI] / prof_loops,
             (double)prof[PR_REST] / prof_loops, (unsigned long)prof_loops);
    }
    memset(prof, 0, sizeof(prof));
    prof_loops = 0;
    memset(&sec, 0, sizeof(sec));
    sec_start = now;
    sdlog_tick(now);
    settings_poll(now);
}

/* ---------------- Befehle ---------------- */
static void print_status(void) {
    outf(false, "# Status: %s freq=%u gain=%u/%u K=%u bw=%u alarm=%.1f/s %us min%u beep=%u minw=%u\n",
         st.zustand == Z_LERNEN ? "lernen" : "aktiv", cfg.freq_mhz, cfg.gain, st.gain_max, cfg.k, cfg.bw_mhz,
         cfg.alarm_x10 / 10.0, cfg.alarm_s, cfg.alarm_min, cfg.beep, detect_min_width);
    outf(false, "#   P0=%.2f (%.2f LSB rms, Streuung %.2f dB) Schwelle %lu/%lu Abdeckung %u promille %u Schnappsch./s\n",
         st.p0, sqrtf(st.p0 / 2), st.p0_spread_db, (unsigned long)thr, (unsigned long)thr_hold, st.cov_promille,
         st.snaps_last_s);
    outf(false, "#   LCD %s id %s madctl=0x%02X inv=%d | touch cal %u %u %u %u swap %u | SD %s | frei %u B\n",
         lcd_name(), lcd_id_text(), cfg.madctl, cfg.invert, cfg.tcal[0], cfg.tcal[1], cfg.tcal[2], cfg.tcal[3],
         cfg.touch_swap, st.sd_ok ? sdlog_file() : "nein", (unsigned)esp_get_free_heap_size());
}

/* Bildschirmfoto: Display-RAM zeilenweise zurücklesen und als Base64 senden (blockierend, ≈ 30 s).
 * Zeilen "P,y,<base64 der Rohbytes>"; Auswertung: tools/cyd_screenshot.py. */
static void screenshot(void) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static char line[16 + (LCD_READ_ROW_BYTES + 2) / 3 * 4 + 2];
    out_flush_blocking();
    int n = snprintf(line, sizeof(line), "# SHOT %u %u %u\n", LCD_W, LCD_H, (unsigned)LCD_READ_ROW_BYTES);
    uart_write_bytes(UART_NUM_0, line, n);
    lcd_read_begin();
    for (int y = 0; y < LCD_H; y++) {
        const uint8_t *p = lcd_read_row(y);
        n = snprintf(line, sizeof(line), "P,%d,", y);
        for (unsigned j = 0; j < LCD_READ_ROW_BYTES; j += 3) {
            uint32_t v = (uint32_t)p[j] << 16;
            if (j + 1 < LCD_READ_ROW_BYTES) v |= (uint32_t)p[j + 1] << 8;
            if (j + 2 < LCD_READ_ROW_BYTES) v |= p[j + 2];
            line[n++] = b64[v >> 18 & 63];
            line[n++] = b64[v >> 12 & 63];
            line[n++] = j + 1 < LCD_READ_ROW_BYTES ? b64[v >> 6 & 63] : '=';
            line[n++] = j + 2 < LCD_READ_ROW_BYTES ? b64[v & 63] : '=';
        }
        line[n++] = '\n';
        uart_write_bytes(UART_NUM_0, line, n); /* blockiert, kein TX-Puffer installiert */
    }
    lcd_read_end();
    n = snprintf(line, sizeof(line), "# SHOT fertig\n");
    uart_write_bytes(UART_NUM_0, line, n);
}

static void print_help(void) {
    outf(false, "# Befehle: M FREQ mhz | M GAIN code | M AUTOGAIN [rms] | M GAINSWEEP | M BW mhz(0=auto) | M K n\n");
    outf(false, "#   M ALARM rate_x10 sek min | M LEARN | M PAGE n | M BEEP 0/1 | M STATUS | M A2 | M TRACE\n");
    outf(false, "#   M SCAN [f0 f1 schritt] | M MINW n | M PROF 0/1 | M CSV 0/1 | M FULLCHECK 0/1 | M BLOCKS\n");
    outf(false, "#   M TCALIB | M TPROBE sek | M LCDTEST | M LCD auto/ili/st | M INV -1/0/1 | M MADCTL hex(0=auto)\n");
    outf(false, "#   M TOUCH 0/1 | M TCAL x0 x1 y0 y1 [swap] | M SHOT (Bildschirmfoto)\n");
    outf(false, "#   M SAVE | M DEFAULTS | M RESTART | sonst: esp-sdr-Befehl (Debug, z. B. GAIN? LPF?)\n");
}

static void handle_action(ui_action_t a) {
    switch (a) {
    case ACT_NEXT_PAGE: ui_set_page(ui_page() + 1); break;
    case ACT_FREQ_DOWN:
    case ACT_FREQ_UP:
        cfg.freq_mhz = (uint16_t)(cfg.freq_mhz + (a == ACT_FREQ_UP ? 5 : -5));
        if (cfg.freq_mhz < FREQ_MIN) cfg.freq_mhz = FREQ_MIN;
        if (cfg.freq_mhz > FREQ_MAX) cfg.freq_mhz = FREQ_MAX;
        settings_dirty();
        apply_radio(true, "Frequenz");
        break;
    case ACT_GAIN_DOWN:
    case ACT_GAIN_UP: {
        int g = cfg.gain + (a == ACT_GAIN_UP ? 2 : -2);
        cfg.gain = (uint8_t)(g < 0 ? 0 : g > (int)st.gain_max ? st.gain_max : g);
        settings_dirty();
        apply_radio(false, "Verstärkung");
        break;
    }
    case ACT_LEARN: start_learning(esp_timer_get_time(), "Taste"); break;
    case ACT_MAXHOLD_RESET: ui_spectrum_reset(); break;
    default: break;
    }
}

static void handle_line(char *line) {
    unsigned a, b, c, d, e;
    float f;
    char word[16];
    if (line[0] != 'M' && line[0] != 'm') {
        sdr_debug_command(line);
        return;
    }
    if (line[1] != ' ') {
        sdr_debug_command(line);
        return;
    }
    char *s = line + 2;
    if (sscanf(s, "FREQ %u", &a) == 1 && a >= FREQ_MIN && a <= FREQ_MAX) {
        cfg.freq_mhz = (uint16_t)a;
        settings_dirty();
        apply_radio(true, "Frequenz");
    } else if (sscanf(s, "GAIN %u", &a) == 1 && a <= st.gain_max) {
        cfg.gain = (uint8_t)a;
        settings_dirty();
        apply_radio(false, "Verstärkung");
    } else if (!strncmp(s, "AUTOGAIN", 8)) {
        if (sscanf(s, "AUTOGAIN %f", &f) != 1 || f <= 0.2f || f > 100) f = 5.0f;
        autogain(f, false);
    } else if (!strcmp(s, "GAINSWEEP")) {
        autogain(5.0f, true);
    } else if (sscanf(s, "BW %u", &a) == 1 && a <= 67) {
        cfg.bw_mhz = (uint8_t)a;
        settings_dirty();
        apply_radio(false, "Bandbreite");
    } else if (sscanf(s, "K %u", &a) == 1 && a >= 2 && a <= 250) {
        cfg.k = (uint8_t)a;
        settings_dirty();
        update_thresholds();
        outf(true, "# K=%u Schwelle %lu/%lu\n", cfg.k, (unsigned long)thr, (unsigned long)thr_hold);
    } else if (sscanf(s, "ALARM %u %u %u", &a, &b, &c) == 3 && a > 0 && a < 65535 && b >= 1 && b <= WIN_N &&
               c < 255) {
        cfg.alarm_x10 = (uint16_t)a;
        cfg.alarm_s = (uint8_t)b;
        cfg.alarm_min = (uint8_t)c;
        settings_dirty();
        outf(true, "# Alarm > %.1f/s ueber %u s, mindestens %u Ereignisse\n", a / 10.0, b, c);
    } else if (!strcmp(s, "LEARN")) {
        start_learning(esp_timer_get_time(), "Befehl");
    } else if (sscanf(s, "PAGE %u", &a) == 1) {
        ui_set_page((int)a);
    } else if (sscanf(s, "BEEP %u", &a) == 1) {
        cfg.beep = a ? 1 : 0;
        settings_dirty();
        if (cfg.beep) beep();
    } else if (!strcmp(s, "STATUS") || !strcmp(s, "CFG")) {
        print_status();
    } else if (sscanf(s, "MINW %u", &a) == 1 && a >= 1 && a <= IMPULS_MAX_W) {
        detect_min_width = a;
        settings_set_u8("minw", (uint8_t)a);
        outf(true, "# Mindestbreite Impuls %u Werte (schmaler = Nadel)\n", a);
    } else if (sscanf(s, "CSV %u", &a) == 1) {
        csv_events = a != 0;
        outf(true, "# Ereigniszeilen %s\n", csv_events ? "an" : "aus");
    } else if (sscanf(s, "PROF %u", &a) == 1) {
        prof_on = a != 0;
    } else if (sscanf(s, "FULLCHECK %u", &a) == 1) {
        sdr_set_full_check(a != 0);
        float p = measure_p(16);
        outf(false, "# FULLCHECK %u: P=%.2f (%.2f LSB rms)\n", a != 0, p, sqrtf(p / 2));
    } else if (!strcmp(s, "BLOCKS")) {
        /* mittlere Leistung je 1024er-Block eines Schnappschusses: zeigt Teilschreibungen */
        const uint32_t *w;
        if (sdr_acquire(SDR_SNAP_N, &w, NULL)) {
            char l[256];
            int n = snprintf(l, sizeof(l), "# BLOCKS:");
            for (unsigned blk = 0; blk < SDR_SNAP_N / 1024; blk++) {
                uint64_t acc = 0;
                int32_t si = 0, sq = 0;
                for (unsigned j = 0; j < 1024; j++) {
                    si += iq_i(w[blk * 1024 + j]);
                    sq += iq_q(w[blk * 1024 + j]);
                }
                for (unsigned j = 0; j < 1024; j++) {
                    int i = iq_i(w[blk * 1024 + j]) - si / 1024, q = iq_q(w[blk * 1024 + j]) - sq / 1024;
                    acc += (uint32_t)(i * i + q * q);
                }
                n += snprintf(l + n, sizeof(l) - n, " %.0f", acc / 1024.0);
            }
            outf(false, "%s\n", l);
        }
    } else if (!strcmp(s, "A2")) {
        test_a2();
    } else if (!strcmp(s, "TRACE")) {
        if (!have_last_imp) {
            outf(false, "# noch kein Impuls\n");
        } else {
            char l[256];
            int n = snprintf(l, sizeof(l), "# TRACE ab %u (Start %u, Breite %u, P0 %.1f):", last_imp.trace_from,
                             last_imp.imp_start, last_imp.imp_width, st.p0);
            for (unsigned j = 0; j < TRACE_N && n < (int)sizeof(l) - 8; j++)
                n += snprintf(l + n, sizeof(l) - n, " %lu", (unsigned long)last_imp.trace[j]);
            outf(false, "%s\n", l);
        }
    } else if (sscanf(s, "LCD %15s", word) == 1) {
        cfg.lcd = !strcmp(word, "ili") ? LCD_ILI9341 : !strcmp(word, "st") ? LCD_ST7789 : LCD_AUTO;
        settings_save_now();
        outf(false, "# LCD gespeichert, wirkt nach M RESTART\n");
    } else if (sscanf(s, "INV %d", (int *)&a) == 1) {
        int v = (int)a;
        cfg.invert = (int8_t)(v < 0 ? -1 : v ? 1 : 0);
        settings_dirty();
        if (cfg.invert >= 0) lcd_set_invert(cfg.invert);
        ui_invalidate();
    } else if (sscanf(s, "MADCTL %x", &a) == 1 && a <= 255) {
        cfg.madctl = (uint8_t)a; /* 0 = nach Controller */
        settings_save_now();
        if (a) lcd_set_madctl(cfg.madctl);
        ui_invalidate();
        outf(false, "# MADCTL 0x%02X gespeichert, sicher wirksam nach M RESTART\n", a);
    } else if (sscanf(s, "TOUCH %u", &a) == 1) {
        touch_debug = a != 0;
    } else if (!strncmp(s, "SCAN", 4)) {
        a = 1850, b = 2750, c = 10;
        sscanf(s, "SCAN %u %u %u", &a, &b, &c);
        if (a >= FREQ_MIN - 50 && b <= FREQ_MAX && a < b && c >= 1) {
            scan(a, b, c);
            start_learning(esp_timer_get_time(), "nach Frequenzsuche");
        }
    } else if (!strcmp(s, "LCDTEST")) {
        static const uint16_t c[] = {C_RED, C_GREEN, C_BLUE, C_WHITE};
        for (int j = 0; j < 4; j++) {
            lcd_fill(0, 0, LCD_W, LCD_H, c[j]);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        ui_invalidate();
        outf(false, "# LCDTEST rot gruen blau weiss fertig\n");
    } else if (!strcmp(s, "SHOT")) {
        screenshot();
    } else if (!strcmp(s, "TCALIB")) {
        touch_calibrate();
        start_learning(esp_timer_get_time(), "nach Kalibrierung");
    } else if (sscanf(s, "TPROBE %u", &a) == 1) {
        /* a Sekunden lang alle 100 ms: IRQ-Pegel und Rohwerte */
        if (a > 60) a = 60;
        for (unsigned j = 0; j < a * 10; j++) {
            int x, y, z, irq;
            touch_probe(&x, &y, &z, &irq);
            outf(false, "# TPROBE irq=%d x=%d y=%d z=%d\n", irq, x, y, z);
            out_flush_blocking();
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    } else if (sscanf(s, "TCAL %u %u %u %u %u", &a, &b, &c, &d, &e) >= 4) {
        cfg.tcal[0] = (uint16_t)a;
        cfg.tcal[1] = (uint16_t)b;
        cfg.tcal[2] = (uint16_t)c;
        cfg.tcal[3] = (uint16_t)d;
        if (sscanf(s, "TCAL %u %u %u %u %u", &a, &b, &c, &d, &e) == 5) cfg.touch_swap = e ? 1 : 0;
        settings_dirty();
        outf(false, "# Touch-Kalibrierung gesetzt\n");
    } else if (!strcmp(s, "SAVE")) {
        outf(false, settings_save_now() ? "# gespeichert\n" : "# Speichern fehlgeschlagen\n");
    } else if (!strcmp(s, "DEFAULTS")) {
        settings_defaults();
        settings_save_now();
        outf(false, "# Werkseinstellungen gespeichert, wirkt nach M RESTART\n");
    } else if (!strcmp(s, "RESTART")) {
        settings_save_now();
        outf(false, "# Neustart\n");
        out_flush_blocking();
        esp_restart();
    } else {
        print_help();
    }
}

static void serial_poll(void) {
    static char line[128];
    static size_t used;
    uint8_t ch;
    while (uart_read_bytes(UART_NUM_0, &ch, 1, 0) == 1) {
        if (ch == '\r') continue;
        if (ch == '\n') {
            line[used] = 0;
            if (used) handle_line(line);
            used = 0;
        } else if (used < sizeof(line) - 1) {
            line[used++] = (char)ch;
        }
    }
}

/* ---------------- Start und Hauptschleife ---------------- */
static void uart_setup(void) {
    const uart_config_t uc = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_param_config(UART_NUM_0, &uc);
    uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
}

static void io_setup(void) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_LED_R) | (1ULL << PIN_LED_G) | (1ULL << PIN_LED_B) | (1ULL << PIN_SPK),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(PIN_SPK, 0);
    led(0, 0, 1);
}

void melder_run(void) {
    settings_load();
    detect_min_width = settings_get_u8("minw", 3);
    uart_setup();
    io_setup();
    memset(&st, 0, sizeof(st));
    st.last_event_us = -1;
    st.p0 = 1;
    for (unsigned j = 0; j < HIST_N; j++) st.hist[j] = -1;
    /* SD zuerst: ihr Fehlerpfad (keine Karte) darf das Display nicht mehr treffen. */
    st.sd_ok = sdlog_init();
    bool lcd_ok = lcd_init(cfg.lcd, cfg.invert, cfg.madctl);
    if (lcd_ok) {
        lcd_text(10, 90, "Überschlagmelder", 3, C_WHITE, C_BLACK);
        lcd_text(10, 130, "esp-sdr, Rauschen wird gelernt ...", 1, C_GREY, C_BLACK);
    }
    touch_init();
    st.gain_max = sdr_gain_max();
    header_lines();
    if (!lcd_ok) outf(true, "# LCD-Initialisierung fehlgeschlagen\n");
    apply_radio(true, "Start");
    out_flush_blocking();
    ui_init();

    int64_t now = esp_timer_get_time();
    sec_start = now;
    int64_t next_sec = now + 1000000, next_yield = now + 50000;
    snap_result_t r;
    for (;;) {
        const uint32_t *w;
        int64_t t_cap = esp_timer_get_time();
        bool ok = sdr_acquire(SDR_SNAP_N, &w, NULL);
        int64_t t_det = esp_timer_get_time();
        prof[PR_ACQ] += t_det - t_cap;
        if (!ok) {
            st.capture_errors++;
            w = NULL;
        } else if (st.zustand == Z_LERNEN) {
            detect_snapshot(w, SDR_SNAP_N, 0, 0, &r);
            sec.snaps++;
            if ((learn_count++ & 3) == 0 && learn_n < LEARN_MAX) learn_vals[learn_n++] = r.mean_p;
            if (t_cap >= learn_until && learn_n >= 16) finish_learning(t_cap);
        } else {
            detect_snapshot(w, SDR_SNAP_N, st.p0, cfg.k, &r);
            on_snapshot(&r, t_cap);
        }
        /* --- ab hier keine Aufnahme aktiv --- */
        now = esp_timer_get_time();
        prof[PR_DET] += now - t_det;
        prof_loops++;
        bool second = now >= next_sec;
        if (second) {
            second_tick(now);
            next_sec += 1000000;
            if (next_sec <= now) next_sec = now + 1000000;
        }
        int64_t t_ui = esp_timer_get_time();
        ui_tick(w, SDR_SNAP_N, now, second);
        int64_t t_rest = esp_timer_get_time();
        prof[PR_UI] += t_rest - t_ui;
        int sx, sy, rx, ry;
        if (touch_tap(&sx, &sy, &rx, &ry)) {
            if (touch_debug) outf(false, "# TOUCH roh %d %d -> %d %d\n", rx, ry, sx, sy);
            handle_action(ui_touch(sx, sy));
        }
        serial_poll();
        out_drain();
        if (now >= next_yield) {
            vTaskDelay(1);
            next_yield = esp_timer_get_time() + 50000;
        }
        prof[PR_REST] += esp_timer_get_time() - t_rest;
    }
}
