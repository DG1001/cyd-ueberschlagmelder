#pragma once
#include <stdbool.h>
#include <stdint.h>

void touch_init(void);
/* Roh lesen (nur wenn gedrückt): x/y 12 Bit, z Druck. */
bool touch_read_raw(int *x, int *y, int *z);
void touch_probe(int *x, int *y, int *z, int *irq);
/* Neuer Tipp (Flanke, entprellt) in Bildschirmkoordinaten. */
bool touch_tap(int *sx, int *sy, int *rx, int *ry);
