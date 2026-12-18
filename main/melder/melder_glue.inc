/* Wird am Ende von main/targets/esp32/receiver.c eingebunden (CONFIG_ESP_SDR_MELDER).
 * Gibt die statischen Empfängerfunktionen über melder.h frei und ersetzt app_main.
 * Bewusst keine Änderung an acquire_iq/tune_rx/apply_gain selbst. */
#include "melder.h"
#include "driver/uart.h"

void burst_serial_attach_uart(void);

void sdr_init(void) {
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));
    prepare_rx();
    gain_max = (REG_READ(RX_GAIN) >> 8) & 127;
    hardware_agc = false; /* feste Verstärkung: die AGC ist für WLAN-Präambeln gebaut, Pegel sollen vergleichbar bleiben */
    apply_gain();
}

unsigned sdr_gain_max(void) {
    return gain_max;
}

void sdr_set_frequency(unsigned mhz) {
    if (!rx_frequency_valid(mhz)) return;
    frequency_mhz = mhz;
    rx_ready = false;
    prepare_rx();
}

void sdr_set_gain(unsigned code) {
    if (code > gain_max) code = gain_max;
    hardware_agc = false;
    gain_code = code;
    apply_gain();
}

void sdr_set_filter(int dcap) {
    rx_filter = dcap < 0 ? -1 : dcap > 127 ? 127 : dcap;
}

int sdr_bandwidth_to_dcap(unsigned mhz) {
    if (!mhz) return -1;
    if (mhz < RX_BANDWIDTH_MIN) mhz = RX_BANDWIDTH_MIN;
    if (mhz > RX_BANDWIDTH_MAX) mhz = RX_BANDWIDTH_MAX;
    return rx_bandwidth_dcap(mhz);
}

/* Wie acquire_iq(), aber mit dünn gesetzten Prüfwörtern: jedes 128. Wort und
 * die Wörter um das Ende statt aller 16384. Spart ~0,5 ms je Schnappschuss.
 * Registerfolge, Statusprüfung und Wiederherstellung sind unverändert. */
#define SPARSE_STEP 128u
static bool acquire_sparse(unsigned n, unsigned clock, unsigned *capture_us) {
    if (rx_recalibration_stale()) prepare_rx();
    REG_WRITE(DUMP_CTRL, 0);
    for (unsigned j = 0; j < CAPACITY; j += SPARSE_STEP) samples[j] = SENTINEL;
    for (unsigned j = n - 4; j < CAPACITY; j++) samples[j] = SENTINEL;
    filter_apply();
    uint32_t adc_on = DPORT_REG_READ(ADC_CTRL) & ADC_ON_FORCE;
    DPORT_REG_WRITE(ADC_CTRL, DPORT_REG_READ(ADC_CTRL) | ADC_ON_FORCE);
    esp_rom_delay_us(2);
    uint32_t owner = DPORT_REG_READ(DPORT_IRAM_DRAM_AHB_SEL_REG);
    uint32_t byte_select = REG_READ(DUMP_BYTES);
    DPORT_REG_WRITE(DPORT_IRAM_DRAM_AHB_SEL_REG, (owner & ~DPORT_MAC_DUMP_MODE_M) | (3 << DPORT_MAC_DUMP_MODE_S));
    REG_WRITE(DUMP_BYTES, 0x03020100);
    uint32_t ctrl = n | ((clock == 0) << 16) | ((clock == 2) << 15);
    REG_WRITE(DUMP_CTRL, ctrl | BIT(31));
    int64_t start = esp_timer_get_time();
    REG_SET_BIT(DUMP_CTRL, BIT(19));
    REG_CLR_BIT(DUMP_CTRL, BIT(19));
    while (!(REG_READ(DUMP_CTRL) & BIT(18)) && esp_timer_get_time() - start < 20000) {}
    uint32_t result = REG_READ(DUMP_CTRL), status = REG_READ(DUMP_STATUS);
    unsigned elapsed = esp_timer_get_time() - start;
    REG_WRITE(DUMP_CTRL, 0);
    esp_rom_delay_us(10);
    DPORT_REG_WRITE(DPORT_IRAM_DRAM_AHB_SEL_REG, owner);
    REG_WRITE(DUMP_BYTES, byte_select);
    DPORT_REG_WRITE(ADC_CTRL, (DPORT_REG_READ(ADC_CTRL) & ~ADC_ON_FORCE) | adc_on);
    filter_restore();
    if (!(result & BIT(18)) || (status & 0x7fff) != n) return false;
    for (unsigned j = 0; j < n; j += SPARSE_STEP)
        if (samples[j] == SENTINEL) return false;
    for (unsigned j = n - 4; j < CAPACITY; j++)
        if ((j < n) == (samples[j] == SENTINEL)) return false;
    *capture_us = elapsed;
    return true;
}

static bool sparse_check = true;
void sdr_set_full_check(bool full) {
    sparse_check = !full;
}

bool sdr_acquire(unsigned n, const uint32_t **words, unsigned *elapsed_us) {
    unsigned elapsed = 0;
    bool ok = sparse_check ? acquire_sparse(n, SDR_CLOCK_80MS, &elapsed) : acquire_iq(n, 0, SDR_CLOCK_80MS, &elapsed);
    *words = samples;
    if (elapsed_us) *elapsed_us = elapsed;
    return ok;
}

void sdr_debug_command(char *line) {
    burst_serial_attach_uart();
    command(line);
}

void app_main(void) {
    sdr_init();
    melder_run();
}
