/* Pulserkennung je Schnappschuss.
 * Durchgang 1 (schnell, ohne Verzweigung je Wert): je Block von 2048 Werten Summe und
 * Maximum von p = (I-dcI)^2 + (Q-dcQ)^2.
 * Örtlicher Rauschpegel = Median der Blockmittel. Ein kurzer Impuls verschiebt ihn kaum,
 * ein zeitweise angehobener Rauschteppich (Einfaltung, Breitbandstörer) hebt ihn mit.
 * Schwelle = K * max(P0, örtlich). Nur Blöcke mit Maximum über der Schwelle werden
 * in Durchgang 2 Wert für Wert nach Läufen durchsucht. */
#include "detect.h"
#include <stddef.h>
#include <string.h>
#include "esp_attr.h"
#include "melder.h"

unsigned detect_min_width = 3;

#define BLK     2048u
#define MAX_BLK 8u

static inline uint32_t power(uint32_t w, int dci, int dcq) {
    int i = iq_i(w) - dci, q = iq_q(w) - dcq;
    return (uint32_t)(i * i + q * q);
}

static inline bool clipped(uint32_t w) {
    int i = iq_i(w), q = iq_q(w);
    return i >= 511 || i <= -512 || q >= 511 || q <= -512;
}

static float median_small(float *v, unsigned n) {
    for (unsigned i = 1; i < n; i++)
        for (unsigned j = i; j > 0 && v[j - 1] > v[j]; j--) {
            float t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    return n & 1 ? v[n / 2] : 0.5f * (v[n / 2 - 1] + v[n / 2]);
}

/* Läufe in [from, to) suchen; Läufe dürfen über 'to' hinaus verfolgt werden. Liefert Index nach dem letzten Lauf. */
static IRAM_ATTR unsigned scan_runs(const uint32_t *w, unsigned n, unsigned from, unsigned to, int dci, int dcq,
                                    uint32_t thr, uint32_t thr_hold, snap_result_t *r) {
    unsigned j = from;
    while (j < to) {
        for (; j < to; j++)
            if (power(w[j], dci, dcq) > thr) break;
        if (j >= to) break;
        unsigned s = j, back = 0;
        while (s > 0 && back < RUN_BACK && power(w[s - 1], dci, dcq) > thr_hold) s--, back++;
        unsigned e = j, gap = 0, k;
        uint32_t peak = 0;
        bool ovl = false;
        for (k = s; k < n; k++) {
            uint32_t q = power(w[k], dci, dcq);
            if (q > thr_hold) {
                e = k;
                gap = 0;
                if (q > peak) peak = q;
                if (clipped(w[k])) ovl = true;
            } else if (k > j && ++gap > RUN_GAP) {
                break;
            }
        }
        unsigned width = e - s + 1;
        bool edge = s == 0 || e + RUN_GAP >= n - 1;
        unsigned cls;
        if (width >= FUNK_MIN_W)
            cls = RUN_FUNK;
        else if (width < detect_min_width && !edge)
            cls = RUN_NADEL;
        else if (width <= IMPULS_MAX_W && !edge)
            cls = RUN_IMPULS; /* vorher und nachher Rauschen */
        else
            cls = RUN_UNKLAR;
        r->runs++;
        if (peak > r->any_peak) r->any_peak = peak;
        if (cls == RUN_IMPULS) {
            r->impulse++;
            if (peak > r->imp_peak) {
                r->imp_peak = peak;
                r->imp_width = width;
                r->imp_start = s;
                r->trace_from = s >= 8 ? s - 8 : 0;
            }
            if (ovl) r->imp_overflow = true;
        } else if (cls == RUN_FUNK) {
            r->funk++;
        } else if (cls == RUN_NADEL) {
            r->nadel++;
        } else {
            r->unklar++;
        }
        j = k + 1;
    }
    return j;
}

IRAM_ATTR void detect_snapshot(const uint32_t *w, unsigned n, float p0, float k, snap_result_t *r) {
    memset(r, 0, offsetof(snap_result_t, trace));
    /* Gleichanteil aus jedem 16. Wert */
    int32_t si = 0, sq = 0;
    unsigned m = 0;
    for (unsigned j = 0; j < n; j += 16, m++) {
        si += iq_i(w[j]);
        sq += iq_q(w[j]);
    }
    const int dci = m ? si / (int32_t)m : 0, dcq = m ? sq / (int32_t)m : 0;
    r->dc_i = dci;
    r->dc_q = dcq;

    /* Durchgang 1: Blocksummen und -maxima (32 Bit: 2048 * 2^19 < 2^31) */
    uint32_t bsum[MAX_BLK], bmax[MAX_BLK];
    unsigned nb = 0;
    uint64_t sum = 0;
    for (unsigned j = 0; j < n && nb < MAX_BLK; j += BLK, nb++) {
        unsigned end = j + BLK < n ? j + BLK : n;
        uint32_t s = 0, mx = 0;
#pragma GCC unroll 4
        for (unsigned i = j; i < end; i++) {
            uint32_t p = power(w[i], dci, dcq);
            s += p;
            mx = p > mx ? p : mx;
        }
        bsum[nb] = s;
        bmax[nb] = mx;
        sum += s;
    }
    float means[MAX_BLK] = {0};
    if (!nb) return;
    for (unsigned b = 0; b < nb; b++) {
        unsigned len = (b + 1) * BLK <= n ? BLK : n - b * BLK;
        means[b] = (float)bsum[b] / (float)len;
    }
    r->local_p = median_small(means, nb);
    r->mean_p = n ? (float)sum / (float)n : 0;
    if (k <= 0) return; /* nur Rauschmessung */

    float ref = r->local_p > p0 ? r->local_p : p0;
    float t = k * ref;
    if (t < 4) t = 4;
    if (t > 4.0e9f) t = 4.0e9f;
    float h = ref * 8;
    if (h > t) h = t;
    if (h < t / 4) h = t / 4;
    const uint32_t thr = (uint32_t)t, thr_hold = (uint32_t)h;
    r->thr = thr;

    /* Durchgang 2: nur Blöcke mit Treffer */
    unsigned next = 0; /* Läufe können in den nächsten Block reichen */
    for (unsigned b = 0; b < nb; b++) {
        unsigned from = b * BLK, to = from + BLK < n ? from + BLK : n;
        if (bmax[b] <= thr) continue;
        if (next > from) from = next;
        if (from >= to) continue;
        next = scan_runs(w, n, from, to, dci, dcq, thr, thr_hold, r);
    }
    if (r->runs) {
        /* Schnappschussmittel ohne Läufe ist nicht mehr sauber: Median der Blöcke verwenden */
        r->mean_p = r->local_p;
    }
    if (r->impulse) {
        for (unsigned t2 = 0; t2 < TRACE_N; t2++) {
            unsigned at = r->trace_from + t2;
            r->trace[t2] = at < n ? power(w[at], dci, dcq) : 0;
        }
    }
}
