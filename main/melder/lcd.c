/* ILI9341/ST7789 über HSPI (SPI2), CYD-Belegung: MOSI 13, MISO 12, SCK 14, CS 15, DC 2, BL 21.
 * Alle Übertragungen sind synchron (polling) und laufen nur aus der Hauptschleife,
 * also nie während einer Aufnahme. Hintergrundlicht fest an (keine PWM). */
#include "lcd.h"
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "font5x7.h"
#include "settings.h"

#define PIN_MOSI 13
#define PIN_MISO 12
#define PIN_SCK  14
#define PIN_CS   15
#define PIN_DC   2
#define PIN_BL   21
#define LCD_HZ   (40 * 1000 * 1000)
#define READ_HZ  (4 * 1000 * 1000)
#define BUF_PX   6144

_Static_assert(sizeof(font5x7) / sizeof(font5x7[0]) == 102, "font table");

static spi_device_handle_t dev;
static uint16_t *buf;
static char name[12] = "?";
static char id_text[48] = "";

static void IRAM_ATTR pre_cb(spi_transaction_t *t) {
    gpio_set_level(PIN_DC, (int)(intptr_t)t->user);
}

static void add_device(int hz) {
    if (dev) spi_bus_remove_device(dev);
    dev = NULL;
    spi_device_interface_config_t dc = {
        .clock_speed_hz = hz,
        .mode = 0,
        .spics_io_num = PIN_CS,
        .queue_size = 2,
        .pre_cb = pre_cb,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dc, &dev));
}

static void send(int dc, const void *data, size_t bytes, uint32_t flags) {
    if (!bytes) return;
    spi_transaction_t t = {
        .length = bytes * 8,
        .tx_buffer = data,
        .user = (void *)(intptr_t)dc,
        .flags = flags,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(dev, &t));
}

static void cmd(uint8_t c, const uint8_t *data, size_t n) {
    send(0, &c, 1, 0);
    if (n) send(1, data, n, 0);
}

static void cmd1(uint8_t c, uint8_t v) {
    cmd(c, &v, 1);
}

/* Liest n Bytes nach einem Befehl; CS bleibt dazwischen aktiv. */
static void read_reg(uint8_t c, uint8_t *out, size_t n) {
    memset(out, 0, n);
    ESP_ERROR_CHECK(spi_device_acquire_bus(dev, portMAX_DELAY));
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &c,
        .user = (void *)0,
        .flags = SPI_TRANS_CS_KEEP_ACTIVE,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(dev, &t));
    uint8_t zero[8] = {0};
    spi_transaction_t r = {
        .length = n * 8,
        .rxlength = n * 8,
        .tx_buffer = zero,
        .rx_buffer = out,
        .user = (void *)1,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(dev, &r));
    spi_device_release_bus(dev);
}

static uint8_t detect(void) {
    uint8_t a[4], b[4];
    read_reg(0x04, a, 4); /* RDDID: 1 Dummy-Bit, dann 24 Bit */
    read_reg(0xD3, b, 4); /* ILI9341 ID4: Dummy-Byte, 00 93 41 */
    uint32_t raw = (uint32_t)a[0] << 24 | (uint32_t)a[1] << 16 | (uint32_t)a[2] << 8 | a[3];
    uint32_t id = (raw >> 7) & 0xFFFFFF;
    snprintf(id_text, sizeof(id_text), "04:%06lX D3:%02X%02X%02X%02X", (unsigned long)id, b[0], b[1], b[2],
             b[3]);
    if ((id >> 16) == 0x85 || id == 0x858552) return LCD_ST7789;
    if (b[2] == 0x93 && b[3] == 0x41) return LCD_ILI9341;
    if (b[1] == 0x93 && b[2] == 0x41) return LCD_ILI9341;
    return LCD_AUTO; /* unbekannt */
}

static void area(int x, int y, int w, int h) {
    uint8_t c[4];
    int x1 = x + w - 1, y1 = y + h - 1;
    c[0] = x >> 8;
    c[1] = x;
    c[2] = x1 >> 8;
    c[3] = x1;
    cmd(0x2A, c, 4);
    c[0] = y >> 8;
    c[1] = y;
    c[2] = y1 >> 8;
    c[3] = y1;
    cmd(0x2B, c, 4);
}

static void window(int x, int y, int w, int h) {
    area(x, y, w, h);
    uint8_t ramwr = 0x2C;
    send(0, &ramwr, 1, 0);
}

/* ---- Bildschirmfoto: Display-RAM zurücklesen (RAMRD 0x2E) ----
 * Der Controller liefert nach Dummy-Takten 3 Byte je Pixel (RGB666 linksbündig). Wie viele
 * Dummy-Bits es sind, hängt vom Controller ab; das wertet tools/cyd_screenshot.py aus. */
void lcd_read_begin(void) {
    add_device(READ_HZ);
}

void lcd_read_end(void) {
    add_device(LCD_HZ);
}

const uint8_t *lcd_read_row(int y) {
    uint8_t *rx = (uint8_t *)buf, *zero = rx + 2048;
    memset(zero, 0, LCD_READ_ROW_BYTES);
    area(0, y, LCD_W, 1);
    ESP_ERROR_CHECK(spi_device_acquire_bus(dev, portMAX_DELAY));
    uint8_t ramrd = 0x2E;
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &ramrd,
        .user = (void *)0,
        .flags = SPI_TRANS_CS_KEEP_ACTIVE,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(dev, &t));
    spi_transaction_t r = {
        .length = LCD_READ_ROW_BYTES * 8,
        .rxlength = LCD_READ_ROW_BYTES * 8,
        .tx_buffer = zero,
        .rx_buffer = rx,
        .user = (void *)1,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(dev, &r));
    spi_device_release_bus(dev);
    return rx;
}

bool lcd_init(uint8_t type, int8_t invert, uint8_t madctl) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_DC) | (1ULL << PIN_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(PIN_BL, 0);
    spi_bus_config_t bc = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BUF_PX * 2 + 16,
    };
    if (spi_bus_initialize(SPI2_HOST, &bc, SPI_DMA_CH_AUTO) != ESP_OK) return false;
    buf = heap_caps_malloc(BUF_PX * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) return false;

    add_device(READ_HZ);
    cmd(0x01, NULL, 0); /* Software-Reset */
    vTaskDelay(pdMS_TO_TICKS(150));
    uint8_t found = detect();
    if (type == LCD_AUTO) type = found == LCD_AUTO ? LCD_ILI9341 : found;
    strcpy(name, type == LCD_ST7789 ? "ST7789" : "ILI9341");
    if (found == LCD_AUTO) strcat(name, "?");
    add_device(LCD_HZ);

    cmd(0x11, NULL, 0); /* Sleep out */
    vTaskDelay(pdMS_TO_TICKS(120));
    if (type == LCD_ILI9341) {
        /* Übliche Stromversorgungs-/Gamma-Einstellungen (ILI9341-Datenblatt-Vorgabe). */
        static const uint8_t pwr1[] = {0x23}, pwr2[] = {0x10}, vcm1[] = {0x3e, 0x28}, vcm2[] = {0x86};
        static const uint8_t frmctr[] = {0x00, 0x18}, dfc[] = {0x08, 0x82, 0x27};
        static const uint8_t gp[] = {0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1,
                                     0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00};
        static const uint8_t gn[] = {0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1,
                                     0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F};
        cmd(0xC0, pwr1, 1);
        cmd(0xC1, pwr2, 1);
        cmd(0xC5, vcm1, 2);
        cmd(0xC7, vcm2, 1);
        cmd(0xB1, frmctr, 2);
        cmd(0xB6, dfc, 3);
        cmd1(0x26, 0x01);
        cmd(0xE0, gp, sizeof(gp));
        cmd(0xE1, gn, sizeof(gn));
    }
    cmd1(0x3A, 0x55); /* 16 Bit/Pixel */
    /* 0 = nach Controller: am CYD2USB (ST7789) am Gerät ermittelt 0xA0 (MY|MV, RGB), ILI9341 üblich 0x28 */
    if (!madctl) madctl = type == LCD_ST7789 ? 0xA0 : 0x28;
    cmd1(0x36, madctl);
    bool inv = invert >= 0 ? invert : false; /* CYD2USB: Inversion aus (am Gerät geprüft) */
    cmd(inv ? 0x21 : 0x20, NULL, 0);
    cmd(0x13, NULL, 0); /* Normal display */
    cmd(0x29, NULL, 0); /* Display on */
    vTaskDelay(pdMS_TO_TICKS(20));
    lcd_fill(0, 0, LCD_W, LCD_H, C_BLACK);
    gpio_set_level(PIN_BL, 1);
    return true;
}

const char *lcd_name(void) {
    return name;
}
const char *lcd_id_text(void) {
    return id_text;
}
void lcd_set_madctl(uint8_t m) {
    cmd1(0x36, m);
}
void lcd_set_invert(bool on) {
    cmd(on ? 0x21 : 0x20, NULL, 0);
}

uint16_t *lcd_buffer(size_t *pixels) {
    if (pixels) *pixels = BUF_PX;
    return buf;
}

void lcd_blit(int x, int y, int w, int h, const uint16_t *px) {
    if (w <= 0 || h <= 0) return;
    window(x, y, w, h);
    send(1, px, (size_t)w * h * 2, 0);
}

void lcd_fill(int x, int y, int w, int h, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0) return;
    size_t total = (size_t)w * h, chunk = total < BUF_PX ? total : BUF_PX;
    uint16_t v = lcd_px(color);
    for (size_t j = 0; j < chunk; j++) buf[j] = v;
    window(x, y, w, h);
    while (total) {
        size_t n = total < chunk ? total : chunk;
        send(1, buf, n * 2, 0);
        total -= n;
    }
}

/* UTF-8 -> Glyph-Index; rückt *s weiter. */
static int next_glyph(const char **s) {
    unsigned char c = (unsigned char)**s;
    if (!c) return -1;
    (*s)++;
    if (c >= 0x20 && c <= 0x7E) return c - 0x20;
    if (c == 0xC3) {
        unsigned char d = (unsigned char)**s;
        if (d) (*s)++;
        switch (d) {
        case 0xA4: return 95;  /* ä */
        case 0xB6: return 96;  /* ö */
        case 0xBC: return 97;  /* ü */
        case 0x84: return 98;  /* Ä */
        case 0x96: return 99;  /* Ö */
        case 0x9C: return 100; /* Ü */
        case 0x9F: return 101; /* ß */
        }
        return '?' - 0x20;
    }
    while ((**s & 0xC0) == 0x80) (*s)++;
    return '?' - 0x20;
}

int lcd_text_width(const char *s, int scale) {
    int n = 0;
    while (next_glyph(&s) >= 0) n++;
    return n * 6 * scale;
}

int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg) {
    int cw = 6 * scale, ch = 8 * scale;
    int per = BUF_PX / (cw * ch);
    if (per < 1) return 0;
    uint16_t f = lcd_px(fg), b = lcd_px(bg);
    int x0 = x;
    int glyphs[64];
    for (;;) {
        int n = 0, g;
        while (n < per && n < 64 && (g = next_glyph(&s)) >= 0) glyphs[n++] = g;
        if (!n) break;
        int w = n * cw;
        if (x + w > LCD_W) {
            n = (LCD_W - x) / cw;
            w = n * cw;
            if (n <= 0) break;
        }
        for (int row = 0; row < ch; row++) {
            int fr = row / scale;
            uint16_t *line = buf + row * w;
            for (int k = 0; k < n; k++) {
                const uint8_t *gl = font5x7[glyphs[k]];
                for (int col = 0; col < cw; col++) {
                    int fc = col / scale;
                    bool on = fc < 5 && fr < 8 && (gl[fc] >> fr) & 1;
                    line[k * cw + col] = on ? f : b;
                }
            }
        }
        lcd_blit(x, y, w, ch, buf);
        x += w;
        if (n < per || x >= LCD_W) {
            if (!*s) break;
            if (x >= LCD_W) break;
        }
    }
    return x - x0;
}

void lcd_text_box(int x, int y, int w, const char *s, int scale, uint16_t fg, uint16_t bg, int align) {
    int tw = lcd_text_width(s, scale);
    if (tw > w) tw = w;
    int off = align == 1 ? (w - tw) / 2 : align == 2 ? w - tw : 0;
    if (off > 0) lcd_fill(x, y, off, 8 * scale, bg);
    int drawn = lcd_text(x + off, y, s, scale, fg, bg);
    int rest = w - off - drawn;
    if (rest > 0) lcd_fill(x + off + drawn, y, rest, 8 * scale, bg);
}
