#include "sdlog.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

#define SD_CS   5
#define SD_SCK  18
#define SD_MOSI 23
#define SD_MISO 19

static FILE *file;
static char path[24] = "";
static int64_t last_sync;
static bool failed;

bool sdlog_init(void) {
    spi_bus_config_t bc = {
        .mosi_io_num = SD_MOSI,
        .miso_io_num = SD_MISO,
        .sclk_io_num = SD_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    if (spi_bus_initialize(SPI3_HOST, &bc, SPI_DMA_CH_AUTO) != ESP_OK) return false;
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = SD_CS;
    slot.host_id = SPI3_HOST;
    esp_vfs_fat_sdmmc_mount_config_t mc = {
        .format_if_mount_failed = false,
        .max_files = 2,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_card_t *card;
    if (esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mc, &card) != ESP_OK) {
        spi_bus_free(SPI3_HOST);
        return false;
    }
    struct stat sb;
    for (unsigned n = 1; n < 10000; n++) {
        snprintf(path, sizeof(path), "/sd/UEB%04u.CSV", n);
        if (stat(path, &sb) != 0) break;
    }
    file = fopen(path, "w");
    if (!file) {
        path[0] = 0;
        return false;
    }
    return true;
}

bool sdlog_ok(void) {
    return file && !failed;
}

const char *sdlog_file(void) {
    return path[0] ? path + 4 : "";
}

void sdlog_write(const char *line, size_t len) {
    if (!file || failed) return;
    if (fwrite(line, 1, len, file) != len) failed = true;
}

void sdlog_tick(int64_t now_us) {
    if (!file || failed) return;
    if (fflush(file) != 0) failed = true;
    if (now_us - last_sync > 10000000) {
        fsync(fileno(file));
        last_sync = now_us;
    }
}
