#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Einordnung nach Breite bei 80 MS/s: kurz = Impuls, lang = Funk (WLAN/BT/Mobilfunk), dazwischen unklar. */
#define IMPULS_MAX_W 40u  /* <= 0,5 us */
#define FUNK_MIN_W   160u /* >= 2 us */
#define RUN_GAP      3u   /* so viele Werte unter der Halteschwelle beenden einen Puls nicht */
#define RUN_BACK     40u  /* Rückwärtssuche der Anstiegsflanke */
#define TRACE_N      64u

/* Mindestbreite eines Impulses: Das 67-MHz-Empfangsfilter verschmiert jeden echten
 * HF-Impuls auf >= 2-3 Werte (Zünder: typ. 4-13). Schmalere Läufe sind "Nadeln"
 * (am Gerät: 1-2 Werte, streng periodisch 1,2926 s, also intern). Einstellbar mit M MINW. */
extern unsigned detect_min_width;

enum { RUN_IMPULS = 0, RUN_UNKLAR = 1, RUN_FUNK = 2, RUN_NADEL = 3 };

typedef struct {
    /* Rauschen / Gleichanteil */
    int dc_i, dc_q;
    float mean_p;  /* mittlere Leistung des Schnappschusses (bei Läufen: Median der Blockmittel) */
    float local_p; /* örtlicher Rauschpegel: Median der Blockmittel */
    uint32_t thr;  /* tatsächlich verwendete Startschwelle */
    /* Zählung */
    unsigned runs, impulse, unklar, funk, nadel;
    /* stärkster Impuls (nur RUN_IMPULS) */
    uint32_t imp_peak;
    unsigned imp_width;
    unsigned imp_start;
    bool imp_overflow;
    /* stärkster Lauf überhaupt (für Diagnose) */
    uint32_t any_peak;
    unsigned trace_from;
    /* Verlauf p um den stärksten Impuls: ab imp_start - 8 (muss letztes Feld sein) */
    uint32_t trace[TRACE_N];
} snap_result_t;

/* p0: gelernter Rauschboden, k: Schwellfaktor. Schwelle = k * max(p0, örtlicher Pegel).
 * k <= 0: nur Rauschmessung (mean_p, local_p). */
void detect_snapshot(const uint32_t *w, unsigned n, float p0, float k, snap_result_t *r);
