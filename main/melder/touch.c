/* XPT2046 per Bit-Banging (eigene Pins am CYD: CLK 25, MOSI 32, MISO 39, CS 33, IRQ 36).
 * HSPI gehört dem Display, VSPI der SD-Karte. Wird nur zwischen Aufnahmen gelesen. */
#include "touch.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "lcd.h"
#include "settings.h"

#define T_CLK  25
#define T_MOSI 32
#define T_MISO 39
#define T_CS   33
#define T_IRQ  36

void touch_init(void) {
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << T_CLK) | (1ULL << T_MOSI) | (1ULL << T_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);
    gpio_config_t in = {
        .pin_bit_mask = (1ULL << T_MISO) | (1ULL << T_IRQ),
        .mode = GPIO_MODE_INPUT,
    };
    gpio_config(&in);
    gpio_set_level(T_CS, 1);
    gpio_set_level(T_CLK, 0);
}

static unsigned xfer(uint8_t command) {
    for (int b = 7; b >= 0; b--) {
        gpio_set_level(T_MOSI, (command >> b) & 1);
        esp_rom_delay_us(1);
        gpio_set_level(T_CLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(T_CLK, 0);
    }
    gpio_set_level(T_MOSI, 0);
    unsigned v = 0;
    for (int b = 0; b < 16; b++) {
        esp_rom_delay_us(1);
        gpio_set_level(T_CLK, 1);
        esp_rom_delay_us(1);
        v = (v << 1) | (unsigned)gpio_get_level(T_MISO);
        gpio_set_level(T_CLK, 0);
    }
    return (v >> 3) & 0xFFF;
}

static int median5(int *a) {
    for (int i = 1; i < 5; i++)
        for (int j = i; j > 0 && a[j - 1] > a[j]; j--) {
            int t = a[j];
            a[j] = a[j - 1];
            a[j - 1] = t;
        }
    return a[2];
}

/* Diagnose: Controller ohne Rücksicht auf den Interrupt lesen. */
void touch_probe(int *x, int *y, int *z, int *irq) {
    *irq = gpio_get_level(T_IRQ);
    gpio_set_level(T_CS, 0);
    int z1 = (int)xfer(0xB1), z2 = (int)xfer(0xC1);
    *x = (int)xfer(0xD1);
    *y = (int)xfer(0x91);
    xfer(0x90);
    gpio_set_level(T_CS, 1);
    *z = z1 + 4095 - z2;
}

bool touch_read_raw(int *x, int *y, int *z) {
    if (gpio_get_level(T_IRQ)) return false;
    gpio_set_level(T_CS, 0);
    int z1 = (int)xfer(0xB1), z2 = (int)xfer(0xC1);
    int zz = z1 + 4095 - z2;
    int xs[5], ys[5];
    for (int j = 0; j < 5; j++) {
        xs[j] = (int)xfer(0xD1);
        ys[j] = (int)xfer(0x91);
    }
    xfer(0x90); /* letzter Befehl mit PD=00: IRQ wieder frei */
    gpio_set_level(T_CS, 1);
    *x = median5(xs);
    *y = median5(ys);
    *z = zz;
    return zz > 300 && zz < 4000;
}

static int map(int v, int a, int b, int out) {
    if (a == b) return 0;
    int r = (v - a) * out / (b - a);
    return r < 0 ? 0 : r >= out ? out - 1 : r;
}

bool touch_tap(int *sx, int *sy, int *rx, int *ry) {
    static bool down;
    static int64_t released;
    int x, y, z;
    bool pressed = touch_read_raw(&x, &y, &z);
    int64_t now = esp_timer_get_time();
    if (!pressed) {
        if (down) released = now;
        down = false;
        return false;
    }
    if (down || now - released < 150000) {
        down = true;
        return false;
    }
    down = true;
    if (cfg.touch_swap) {
        int t = x;
        x = y;
        y = t;
    }
    if (rx) *rx = x;
    if (ry) *ry = y;
    *sx = map(x, cfg.tcal[0], cfg.tcal[1], LCD_W);
    *sy = map(y, cfg.tcal[2], cfg.tcal[3], LCD_H);
    return true;
}
