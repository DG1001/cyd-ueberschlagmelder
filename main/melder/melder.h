/* Überschlagmelder: Schnittstelle zwischen dem esp-sdr-Empfänger (receiver.c,
 * über melder_glue.inc) und der Anwendung. Alle sdr_*-Funktionen laufen im
 * Hauptschleifen-Task; nie während einer Aufnahme SPI/SD/Display bedienen. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Aufnahme: 80 MS/s, volle Schnappschusslänge. */
#define SDR_CLOCK_80MS  1u
#define SDR_RATE_HZ     80000000u
#define SDR_SNAP_N      16380u /* MAX_SAMPLES in receiver.c */
#define SDR_SNAP_US_X100 ((SDR_SNAP_N * 100000u) / (SDR_RATE_HZ / 1000u)) /* 20475 */

void sdr_init(void);                 /* NVS, Wi-Fi NULL/promiscuous, RX vorbereiten */
unsigned sdr_gain_max(void);
void sdr_set_frequency(unsigned mhz); /* inkl. Rekalibrierung, einige ms */
void sdr_set_gain(unsigned code);    /* feste (manuelle) Verstärkung */
void sdr_set_filter(int dcap);       /* -1 = PHY-Vorgabe, sonst 7-Bit-Kondensatorcode */
int sdr_bandwidth_to_dcap(unsigned mhz);
/* Ein Schnappschuss; *words zeigt in den reservierten Aufnahmebereich
 * (I in Bit 0..9, Q in Bit 10..19, je 10 Bit mit Vorzeichen). */
bool sdr_acquire(unsigned n, const uint32_t **words, unsigned *elapsed_us);
/* true: Original-acquire_iq mit voller Prüfmuster-Kontrolle (langsamer). */
void sdr_set_full_check(bool full);
/* Upstream-Befehlsparser (Debug), antwortet auf UART0. */
void sdr_debug_command(char *line);

/* Anwendung (melder_main.c), wird von app_main nach sdr_init() gerufen. */
void melder_run(void);

static inline int iq_i(uint32_t w) {
    return (int32_t)(w << 22) >> 22;
}
static inline int iq_q(uint32_t w) {
    return (int32_t)(w << 12) >> 22;
}
