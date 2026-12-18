#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* microSD über VSPI (CS 5, SCK 18, MOSI 23, MISO 19). Eine Datei je Start. */
bool sdlog_init(void);
bool sdlog_ok(void);
const char *sdlog_file(void);
void sdlog_write(const char *line, size_t len);
void sdlog_tick(int64_t now_us); /* einmal je Sekunde: flush, alle 10 s fsync */
