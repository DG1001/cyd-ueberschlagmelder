#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LCD_W 320
#define LCD_H 240

/* RGB565 */
#define C_BLACK  0x0000
#define C_WHITE  0xFFFF
#define C_GREY   0x8410
#define C_DGREY  0x2945
#define C_RED    0xF800
#define C_GREEN  0x07E0
#define C_DGREEN 0x0320
#define C_BLUE   0x001F
#define C_CYAN   0x07FF
#define C_YELLOW 0xFFE0
#define C_ORANGE 0xFD20

/* type: LCD_AUTO/LCD_ILI9341/LCD_ST7789 aus settings.h; invert -1 = nach Controller. */
bool lcd_init(uint8_t type, int8_t invert, uint8_t madctl);
const char *lcd_name(void);   /* "ILI9341", "ST7789", "?" */
const char *lcd_id_text(void); /* rohe ID-Bytes für die Diagnose */
void lcd_set_madctl(uint8_t madctl);
void lcd_set_invert(bool on);

/* Gemeinsamer Zeichenpuffer (DMA-fähig, Pixel schon in Bus-Byte-Reihenfolge). */
uint16_t *lcd_buffer(size_t *pixels);
static inline uint16_t lcd_px(uint16_t c) {
    return (uint16_t)((c >> 8) | (c << 8));
}
void lcd_blit(int x, int y, int w, int h, const uint16_t *px); /* w*h <= Puffer */
void lcd_fill(int x, int y, int w, int h, uint16_t color);
/* Text mit 5x7-Font im 6x8-Raster, Faktor scale; UTF-8 äöüÄÖÜß. Liefert Breite. */
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg);
int lcd_text_width(const char *s, int scale);
/* Text in ein Feld fester Breite schreiben, Rest mit Hintergrund füllen; align 0/1/2 = l/m/r. */
void lcd_text_box(int x, int y, int w, const char *s, int scale, uint16_t fg, uint16_t bg, int align);

/* Bildschirmfoto: begin, je Zeile lcd_read_row (rohe Bytes, gültig bis zum nächsten LCD-Aufruf), end.
 * Zwischen begin und end nicht zeichnen. */
#define LCD_READ_ROW_BYTES (LCD_W * 3 + 4)
void lcd_read_begin(void);
const uint8_t *lcd_read_row(int y);
void lcd_read_end(void);
