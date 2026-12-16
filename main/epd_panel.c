/*
 * MoInk A0 4-colour e-paper driver adapted to the ESP-IDF strip API.
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "epd_panel.h"
#include "display/clock_waveform.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "epd";

static void stage_fail(epd_stage_t stage, esp_err_t err, const char *what);
esp_err_t epd_write_line(int y, const uint8_t *line192);

/* Commands used by the MoInk A0 driver and retained waveform helpers. */
#define CMD_PSR        0x00u /* panel setting            */
#define CMD_PWR        0x01u /* power setting            */
#define CMD_POF        0x02u /* power off                */
#define CMD_PON        0x04u /* power on                 */
#define CMD_BTST       0x06u /* booster soft start       */
#define CMD_DSLP       0x07u /* deep sleep               */
#define CMD_DTM        0x10u /* data start transmission  */
#define CMD_DRF        0x12u /* display refresh          */
#define CMD_LUT        0x20u /* update driving waveform  */
#define CMD_PLL        0x30u /* PLL control              */
#define CMD_VCOM       0x50u /* VCOM / data interval     */
#define CMD_TCON       0x60u /* TCON setting             */
#define CMD_TRES       0x61u /* resolution setting       */
#define CMD_GSST       0x65u /* GSST setting             */
#define CMD_PTL        0x83u /* partial window           */
#define CMD_AN_TM      0xAAu /* analog/analog mode       */
#define CMD_CCSET      0xE3u /* cascade setting          */
#define CMD_TSSET      0x84u /* temperature sensor        */

/* Legacy console controls; MoInk A0 always sends one row per window. */
static const char *XFER_NAMES[] = {"chunk(8K)", "line(192B)", "byte(1B)",
                                   "continuous"};

static spi_device_handle_t s_spi;
static bool s_bus_ready;
/* The framebuffer is now a fixed 16-row strip (16 x 192 = 3072 bytes). Only
 * the currently active strip is drawn into; primitives clip to it in native
 * coordinates. No 106 KiB allocation is needed. */
static uint8_t s_strip[EPD_STRIP_ROWS][EPD_BYTES_PER_LINE];
static int s_strip_y0;             /* current active strip's first row (native y), -1 = none */
static bool s_strip_active;
static epd_diag_t s_diag;
static bool s_clock_profile_loaded;
static uint8_t s_custom_lut[CLOCK_WAVEFORM_BYTES];

static epd_xfer_mode_t s_xfer = EPD_XFER_LINE;
/* Compatibility selector; A0 always uses one-row windows. */
static epd_frame_mode_t s_frame_mode = EPD_FRAME_PER_LINE;
static uint32_t s_clock_hz = EPD_SPI_HZ;
static int s_x_offset = 0;
/* MoInk A0 default PSR value is 0x0B. */
static bool s_psr_normal = true;
void epd_set_init_variant(bool variant)
{
    if (variant) {
        ESP_LOGW(TAG, "MoInk A0 has one supported initialization sequence; variant ignored");
    }
}

bool epd_init_variant(void) { return false; }
static const char *FRAME_NAMES[] = {"sweep", "per-line"};

/* Compatibility switch; MoInk A0 always programs a row window. */
static bool s_use_partial_window = true;

void epd_set_partial_window_mode(bool enabled)
{
    s_use_partial_window = true;
    ESP_LOGW(TAG, "MoInk A0 always programs a 0x83 one-row window (requested %s)",
             enabled ? "ON" : "OFF");
}

bool epd_partial_window_mode(void) { return s_use_partial_window; }

void epd_set_xfer_mode(epd_xfer_mode_t mode)
{
    s_xfer = mode;
    ESP_LOGW(TAG, "A0 row data framing is fixed; compatibility mode=%s",
             XFER_NAMES[mode]);
}

epd_xfer_mode_t epd_xfer_mode(void) { return s_xfer; }

const char *epd_xfer_mode_name(epd_xfer_mode_t mode)
{
    return XFER_NAMES[mode];
}

void epd_set_frame_mode(epd_frame_mode_t mode)
{
    s_frame_mode = mode;
    ESP_LOGW(TAG, "A0 frame strategy is fixed to row windows; compatibility mode=%s",
             FRAME_NAMES[mode]);
}

epd_frame_mode_t epd_frame_mode(void) { return s_frame_mode; }

const char *epd_frame_mode_name(epd_frame_mode_t mode)
{
    return FRAME_NAMES[mode];
}

/*
 * Experiment switches retained for the live-console bring-up comparison. The
 * frame is now always streamed as 16-row strips, but the setters below remain
 * public API consumed by the diagnostic console.
 */
static bool s_column_major = false;
static bool s_interleaved = false;

void epd_set_interleaved(bool enabled)
{
    s_interleaved = enabled;
    ESP_LOGW(TAG, "MoInk A0 row-window mapping uses rowmap; legacy flag=%d",
             (int)enabled);
}

bool epd_interleaved(void) { return s_interleaved; }

static const char *ROWMAP_NAMES[] = {"linear", "interleave", "interleave2"};

void epd_set_column_major(bool enabled)
{
    s_column_major = enabled;
    ESP_LOGW(TAG, "wire layout: %s", enabled ? "column-major" : "row-major");
}

bool epd_column_major(void) { return s_column_major; }

/* MoInk A0 consumes image rows bottom-up and maps them onto alternating
 * physical gate banks. */
static epd_rowmap_t s_rowmap = EPD_MAP_INTERLEAVE;

static int physical_row(int logical)
{
    switch (s_rowmap) {
    case EPD_MAP_INTERLEAVE: {
        const int scan = EPD_HEIGHT - 1 - logical;
        return scan < EPD_HEIGHT / 2 ? scan * 2
                                     : 2 * (EPD_HEIGHT - scan) - 1;
    }
    case EPD_MAP_INTERLEAVE2: {
        const int scan = EPD_HEIGHT - 1 - logical;
        return scan < EPD_HEIGHT / 2 ? scan * 2 + 1
                                     : 2 * (EPD_HEIGHT - scan) - 2;
    }
    case EPD_MAP_LINEAR:
    default:
        return logical;
    }
}

static int logical_row_for_physical(int physical)
{
    if (physical < 0 || physical >= EPD_HEIGHT) return -1;
    switch (s_rowmap) {
    case EPD_MAP_INTERLEAVE:
        return (physical & 1)
            ? (physical - 1) / 2
            : EPD_HEIGHT - 1 - physical / 2;
    case EPD_MAP_INTERLEAVE2:
        return (physical & 1)
            ? EPD_HEIGHT - 1 - (physical - 1) / 2
            : physical / 2;
    case EPD_MAP_LINEAR:
    default:
        return physical;
    }
}

void epd_set_rowmap(epd_rowmap_t map)
{
    s_rowmap = map;
    ESP_LOGW(TAG, "row mapping: %s", ROWMAP_NAMES[map]);
}

epd_rowmap_t epd_rowmap(void) { return s_rowmap; }

const char *epd_rowmap_name(epd_rowmap_t map) { return ROWMAP_NAMES[map]; }

bool epd_psr_normal(void) { return s_psr_normal; }

void epd_set_psr_normal(bool normal)
{
    s_psr_normal = normal;
    ESP_LOGW(TAG, "PSR scan direction: %s",
             normal ? "reference (SHL=1 UD=1)" : "flipped (SHL=0 UD=0)");
}

/* MoInk A0 uses a one-row PTL window before every DTM write. */
static bool s_physical_frame = true;

void epd_set_physical_frame(bool enabled)
{
    s_physical_frame = true;
    ESP_LOGW(TAG, "MoInk A0 uses unpadded 768x552 geometry (requested padded mode: %s)",
             enabled ? "enabled" : "disabled");
}

bool epd_physical_frame(void) { return s_physical_frame; }

/* The MoInk A0 sequence goes directly from row writes to DRF without DSP. */
void epd_set_data_stop(bool enabled)
{
    if (enabled) {
        ESP_LOGW(TAG, "MoInk A0 does not use R11H/DSP; request ignored");
    }
}

bool epd_data_stop_enabled(void) { return false; }

esp_err_t epd_data_stop(bool *data_flag)
{
    if (data_flag) *data_flag = false;
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t write_cmd(uint8_t cmd);

static uint8_t reverse_moink_pixel_pairs(uint8_t value)
{
    return (uint8_t)(((value & 0x03u) << 6) |
                     ((value & 0x0Cu) << 2) |
                     ((value & 0x30u) >> 2) |
                     ((value & 0xC0u) >> 6));
}

static void reverse_moink_a0_row(uint8_t *row, size_t byte_count)
{
    for (size_t left = 0, right = byte_count; left < right;) {
        --right;
        const uint8_t first = row[left];
        const uint8_t last = row[right];
        row[left] = reverse_moink_pixel_pairs(last);
        row[right] = reverse_moink_pixel_pairs(first);
        ++left;
    }
}

static void pack_moink_a0_row(int logical, uint8_t *out)
{
    const int row = logical - s_strip_y0;
    memcpy(out, s_strip[row], EPD_BYTES_PER_LINE);
    reverse_moink_a0_row(out, EPD_BYTES_PER_LINE);
}

uint32_t epd_clock_hz(void) { return s_clock_hz; }

void epd_set_x_offset(int offset)
{
    if (offset < 0) {
        offset = 0;
    }
    if (offset > EPD_WIDTH) {
        offset = EPD_WIDTH;
    }
    s_x_offset = offset;
    ESP_LOGW(TAG, "frame x offset: %d px", offset);
}

int epd_x_offset(void) { return s_x_offset; }

void epd_set_clock_hz(uint32_t hz)
{
    if (!s_bus_ready || hz == s_clock_hz) {
        s_clock_hz = hz;
        return;
    }
    /* The SPI device has to be re-created for a frequency change, because
     * re-adding an existing device fails outright. */
    spi_bus_remove_device(s_spi);
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = (int)hz,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    esp_err_t err = spi_bus_add_device(EPD_SPI_HOST, &devcfg, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot set SPI clock to %" PRIu32 " Hz: %s", hz,
                 esp_err_to_name(err));
        /* Put the old device back so the panel stays usable. */
        devcfg.clock_speed_hz = (int)s_clock_hz;
        spi_bus_add_device(EPD_SPI_HOST, &devcfg, &s_spi);
        return;
    }
    s_clock_hz = hz;
    ESP_LOGW(TAG, "SPI clock: %" PRIu32 " Hz", hz);
}

/* ------------------------------------------------------------- diagnostics - */

const epd_diag_t *epd_diag(void) { return &s_diag; }

const char *epd_stage_name(epd_stage_t stage)
{
    switch (stage) {
    case EPD_STAGE_IDLE:         return "IDLE";
    case EPD_STAGE_BUS_UP:       return "BUS_UP";
    case EPD_STAGE_RESET:        return "RESET";
    case EPD_STAGE_BUSY_RELEASE: return "BUSY_RELEASE";
    case EPD_STAGE_REGISTERS:    return "REGISTERS";
    case EPD_STAGE_POWER_ON:     return "POWER_ON";
    case EPD_STAGE_DATA:         return "DATA";
    case EPD_STAGE_REFRESH:      return "REFRESH";
    case EPD_STAGE_POWER_OFF:    return "POWER_OFF";
    case EPD_STAGE_SLEEP:        return "SLEEP";
    default:                     return "?";
    }
}

int epd_busy_level(void)
{
    return gpio_get_level(PIN_EPD_BUSY);
}

static void stage_fail(epd_stage_t stage, esp_err_t err, const char *what)
{
    s_diag.last_stage = stage;
    s_diag.last_err = err;
    ESP_LOGE(TAG, "stage %s FAILED (%s): %s", epd_stage_name(stage),
             esp_err_to_name(err), what);
}

/* ---------------------------------------------------------------- low level - */

static esp_err_t spi_tx(const uint8_t *buf, size_t len)
{
    if (len == 0) {
        return ESP_OK;
    }
    /* The whole frame fits in one transaction; the driver splits it internally
     * as needed. Command byte and payload are sent together with DC held low
     * for the first byte only, which is exactly what the panel requires. */
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = buf,
    };
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t write_cmd(uint8_t cmd)
{
    gpio_set_level(PIN_EPD_DC, 0);
    gpio_set_level(PIN_EPD_CS, 0);
    esp_err_t err = spi_tx(&cmd, 1);
    gpio_set_level(PIN_EPD_CS, 1);
    return err;
}

static esp_err_t cmd_with_data(uint8_t cmd, const uint8_t *data, size_t len)
{
    gpio_set_level(PIN_EPD_CS, 0);
    gpio_set_level(PIN_EPD_DC, 0);
    esp_err_t err = spi_tx(&cmd, 1);
    if (err != ESP_OK) {
        gpio_set_level(PIN_EPD_CS, 1);
        return err;
    }
    if (len > 0) {
        gpio_set_level(PIN_EPD_DC, 1);
        err = spi_tx(data, len);
    }
    gpio_set_level(PIN_EPD_CS, 1);
    return err;
}

/* -------------------------------------------------------------------- busy - */

esp_err_t epd_wait_busy(uint32_t timeout_ms)
{
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + (int64_t)timeout_ms * 1000;
    int loops = 0;

    while (gpio_get_level(PIN_EPD_BUSY) != EPD_BUSY_READY_LEVEL) {
        loops++;
        /* MoInk A0 polls BUSY at 10 ms intervals. */
        vTaskDelay(pdMS_TO_TICKS(10));
        if (esp_timer_get_time() >= deadline) {
            s_diag.busy_loop_count = loops;
            s_diag.last_busy_wait_us = esp_timer_get_time() - start;
            s_diag.busy_timeouts++;
            ESP_LOGE(TAG, "BUSY stuck LOW for %u ms (BUSY=GPIO%d, %d polls)",
                     (unsigned)timeout_ms, PIN_EPD_BUSY, loops);
            return ESP_ERR_TIMEOUT;
        }
    }

    s_diag.busy_loop_count = loops;
    s_diag.last_busy_wait_us = esp_timer_get_time() - start;
    return ESP_OK;
}

/* ------------------------------------------------------------------- reset - */

static esp_err_t epd_hw_reset(void)
{
    /* Match MoInk A0's reset pulse: 20 ms pre-delay, 40 ms low, 50 ms
     * post-delay. */
    gpio_set_level(PIN_EPD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_EPD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(40));
    gpio_set_level(PIN_EPD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

/* -------------------------------------------------------------------- init - */

esp_err_t epd_bus_init(void)
{
    if (s_bus_ready) {
        return ESP_OK;
    }
    s_diag.last_stage = EPD_STAGE_BUS_UP;

    /* Sample BUSY before wiring anything else up: a floating or stuck pin here
     * is the cheapest possible hardware fault to spot. */
    gpio_config_t busy_cfg = {
        .pin_bit_mask = 1ULL << PIN_EPD_BUSY,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&busy_cfg));
    vTaskDelay(pdMS_TO_TICKS(2));
    s_diag.busy_level_at_boot = gpio_get_level(PIN_EPD_BUSY);

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << PIN_EPD_CS) | (1ULL << PIN_EPD_DC) |
                        (1ULL << PIN_EPD_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out_cfg));

    gpio_set_level(PIN_EPD_CS, 1);
    gpio_set_level(PIN_EPD_DC, 1);
    gpio_set_level(PIN_EPD_RST, 1);

    spi_bus_config_t buscfg = {
        .mosi_io_num = PIN_EPD_DIN,
        .miso_io_num = -1,
        .sclk_io_num = PIN_EPD_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = EPD_SPI_MAX_XFER,
    };
    esp_err_t err = spi_bus_initialize(EPD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_BUS_UP, err, "spi_bus_initialize");
        return err;
    }

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = (int)s_clock_hz,
        .mode = 0,
        .spics_io_num = -1,
        /* MoInk A0 drives CS manually around command/data sequences. */
        .queue_size = 1,
    };
    err = spi_bus_add_device(EPD_SPI_HOST, &devcfg, &s_spi);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_BUS_UP, err, "spi_bus_add_device");
        return err;
    }

    s_bus_ready = true;
    ESP_LOGI(TAG, "bus up: host=%d sck=IO%d mosi=IO%d cs=IO%d dc=IO%d rst=IO%d busy=IO%d @%d Hz",
             EPD_SPI_HOST, PIN_EPD_SCK, PIN_EPD_DIN, PIN_EPD_CS, PIN_EPD_DC,
             PIN_EPD_RST, PIN_EPD_BUSY, EPD_SPI_HZ);
    ESP_LOGI(TAG, "BUSY at boot = %d (1=ready, 0=busy/stuck)",
             s_diag.busy_level_at_boot);
    return ESP_OK;
}

esp_err_t epd_init(void)
{
    s_clock_profile_loaded = false;
    if (!s_bus_ready) {
        esp_err_t err = epd_bus_init();
        if (err != ESP_OK) {
            return err;
        }
    }

    /* --- reset ---------------------------------------------------------- */
    s_diag.last_stage = EPD_STAGE_RESET;
    ESP_LOGI(TAG, "resetting panel...");
    epd_hw_reset();

    /* --- BUSY must be released ------------------------------------------ */
    s_diag.last_stage = EPD_STAGE_BUSY_RELEASE;
    esp_err_t err = epd_wait_busy(EPD_RESET_BUSY_MS);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_BUSY_RELEASE, err,
                   "panel never released BUSY after reset");
        ESP_LOGE(TAG, "check: panel power (VDD/VCI/boost), FPC seating, "
                      "BUSY=IO%d wiring, RST=IO%d, and CS/DC/SCK/DIN",
                 PIN_EPD_BUSY, PIN_EPD_RST);
        return err;
    }
    ESP_LOGI(TAG, "BUSY released after reset in %lld us",
             (long long)s_diag.last_busy_wait_us);
    /* MoInk A0 waits 30 ms after BUSY release before programming registers. */
    vTaskDelay(pdMS_TO_TICKS(30));

    s_diag.last_stage = EPD_STAGE_REGISTERS;
    const uint8_t psr[] = {s_psr_normal ? 0x0B : 0x03};
    const uint8_t tres[] = {
        EPD_WIDTH >> 8, EPD_WIDTH & 0xFF,
        EPD_HEIGHT >> 8, EPD_HEIGHT & 0xFF
    };
    err = cmd_with_data(CMD_PSR, psr, sizeof(psr));
    if (err == ESP_OK) err = cmd_with_data(CMD_TRES, tres, sizeof(tres));
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_REGISTERS, err, "MoInk A0 PSR/TRES");
        return err;
    }

    err = epd_power_on();
    if (err != ESP_OK) return err;

    s_diag.last_stage = EPD_STAGE_IDLE;
    s_diag.last_err = ESP_OK;
    ESP_LOGI(TAG, "MoInk A0 registers programmed (%dx%d, %d byte frame)",
             EPD_WIDTH, EPD_HEIGHT,
             EPD_PHYS_FRAME_BYTES);
    return ESP_OK;
}

/* ---------------------------------------------------------------- framebuf - */

esp_err_t epd_fb_alloc(void)
{
    /* 条带缓冲为静态数组，无需运行时分配。 */
    s_strip_active = false;
    return ESP_OK;
}

void epd_strip_begin(int y0)
{
    if (y0 < 0) y0 = 0;
    if (y0 >= EPD_HEIGHT) y0 = EPD_HEIGHT - (int)EPD_STRIP_ROWS;
    s_strip_y0 = y0;
    s_strip_active = true;
    /* 白 = 0x55（4 像素均为白 01）。 */
    const uint8_t white = 0x55u;
    for (size_t i = 0; i < EPD_STRIP_ROWS; ++i) {
        memset(s_strip[i], white, EPD_BYTES_PER_LINE);
    }
}

bool epd_strip_active(void) { return s_strip_active; }

uint8_t *epd_strip_pixels(void) { return (uint8_t *)&s_strip; }

void epd_strip_copy(const uint8_t *src, size_t src_stride, int rows)
{
    if (!src || !s_strip_active) return;
    if (rows > (int)EPD_STRIP_ROWS) rows = (int)EPD_STRIP_ROWS;
    for (int r = 0; r < rows; ++r) {
        memcpy(s_strip[r], src + (size_t)r * src_stride, EPD_BYTES_PER_LINE);
    }
}

void epd_fb_fill(uint8_t color)
{
    if (!s_strip_active) return;
    uint8_t packed = (uint8_t)((color << 6) | (color << 4) | (color << 2) | color);
    for (size_t i = 0; i < EPD_STRIP_ROWS; ++i) {
        memset(s_strip[i], packed, EPD_BYTES_PER_LINE);
    }
}

void epd_fb_set_pixel(int x, int y, uint8_t color)
{
    if (!s_strip_active || x < 0 || y < 0 || x >= EPD_WIDTH) {
        return;
    }
    const int r = y - s_strip_y0;
    if (r < 0 || r >= (int)EPD_STRIP_ROWS) {
        return; /* 不在当前条带，丢弃 */
    }
    size_t idx = (size_t)(x >> 2);
    int shift = 6 - 2 * (x & 3);
    uint8_t *byte = &s_strip[r][idx];
    *byte = (uint8_t)((*byte & ~(0x03u << shift)) | ((color & 0x03u) << shift));
}

void epd_fb_hline(int x0, int x1, int y, uint8_t color)
{
    if (x0 > x1) {
        int t = x0;
        x0 = x1;
        x1 = t;
    }
    for (int x = x0; x <= x1; x++) {
        epd_fb_set_pixel(x, y, color);
    }
}

void epd_fb_vline(int x, int y0, int y1, uint8_t color)
{
    if (y0 > y1) {
        int t = y0;
        y0 = y1;
        y1 = t;
    }
    for (int y = y0; y <= y1; y++) {
        epd_fb_set_pixel(x, y, color);
    }
}

void epd_fb_rect(int x, int y, int w, int h, uint8_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    epd_fb_hline(x, x + w - 1, y, color);
    epd_fb_hline(x, x + w - 1, y + h - 1, color);
    epd_fb_vline(x, y, y + h - 1, color);
    epd_fb_vline(x + w - 1, y, y + h - 1, color);
}

void epd_fb_rect_fill(int x, int y, int w, int h, uint8_t color)
{
    for (int row = y; row < y + h; row++) {
        epd_fb_hline(x, x + w - 1, row, color);
    }
}

void epd_fb_rect_fill_frame(int x, int y, int w, int h, uint8_t color, int thickness)
{
    for (int t = 0; t < thickness; t++) {
        epd_fb_rect(x + t, y + t, w - 2 * t, h - 2 * t, color);
    }
}

/* ------------------------------------------------------------------- fonts - */

/* 5x7 glyphs, one byte per row, bit 4 = leftmost column. */
typedef struct {
    char c;
    uint8_t rows[7];
} glyph_t;

static const glyph_t FONT5X7[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
    {':', {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}},
    {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
};

void epd_fb_char(int x, int y, char c, uint8_t color, int scale)
{
    if (scale < 1) {
        scale = 1;
    }
    if (c >= 'a' && c <= 'z') {
        c = (char)(c - 'a' + 'A');
    }
    const uint8_t *rows = NULL;
    static const uint8_t blank[7] = {0};
    for (size_t i = 0; i < sizeof(FONT5X7) / sizeof(FONT5X7[0]); i++) {
        if (FONT5X7[i].c == c) {
            rows = FONT5X7[i].rows;
            break;
        }
    }
    if (!rows) {
        rows = blank;
    }
    for (int r = 0; r < 7; r++) {
        for (int b = 0; b < 5; b++) {
            if (rows[r] & (1u << (4 - b))) {
                if (scale == 1) {
                    epd_fb_set_pixel(x + b, y + r, color);
                } else {
                    epd_fb_rect_fill(x + b * scale, y + r * scale, scale, scale, color);
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ update - */

static esp_err_t epd_set_full_window(void)
{
    const uint16_t w = EPD_WIDTH;
    const uint16_t h = EPD_HEIGHT;
    uint8_t win[9] = {0x00, 0x00,
                      (uint8_t)((w - 1) >> 8), (uint8_t)((w - 1) & 0xFF),
                      0x00, 0x00,
                      (uint8_t)((h - 1) >> 8), (uint8_t)((h - 1) & 0xFF),
                      0x01};
    return cmd_with_data(CMD_PTL, win, sizeof(win));
}

/* Existing R27 local-refresh profile retained from the application driver. */
static esp_err_t epd_custom_registers(uint8_t pll)
{
    const uint8_t psr[] = {0x4b, 0xf9};
    const uint8_t power[] = {0x3f, 0x00, 0x14, 0x00, 0x50, 0x14};
    esp_err_t err = cmd_with_data(CMD_PSR, psr, sizeof(psr));
    if (err == ESP_OK) err = cmd_with_data(CMD_PWR, power, sizeof(power));
    if (err == ESP_OK) err = cmd_with_data(CMD_PLL, &pll, 1);
    return err;
}

static esp_err_t epd_clock_profile_install(void)
{
    if (s_clock_profile_loaded) return ESP_OK;
    esp_err_t err = epd_custom_registers(7);
    if (err != ESP_OK) return err;
    /* The full panel RAM remains intact while this experimental LUT updates
     * just the clock ROI. */
    if (!clock_waveform_build_r27(s_custom_lut, sizeof(s_custom_lut))) return ESP_ERR_INVALID_STATE;
    err = cmd_with_data(CMD_LUT, s_custom_lut, sizeof(s_custom_lut));
    if (err == ESP_OK) s_clock_profile_loaded = true;
    return err;
}

static esp_err_t epd_wait_drive(void)
{
    /* Wait for the BUSY falling edge as well. The controller can briefly
     * report READY after accepting DRF, before it starts driving the panel. */
    const int64_t issued = esp_timer_get_time();
    while (epd_busy_level() == EPD_BUSY_READY_LEVEL) {
        const int64_t waited = esp_timer_get_time() - issued;
        if (waited >= 2000000) return ESP_ERR_TIMEOUT;
        if (waited < 10000) esp_rom_delay_us(50);
        else vTaskDelay(1);
    }
    return epd_wait_busy(EPD_BUSY_TIMEOUT_MS);
}

static esp_err_t epd_checked_refresh(unsigned scans, unsigned period_us)
{
    const uint8_t zero = 0;
    esp_err_t err = cmd_with_data(CMD_DRF, &zero, 1);
    if (err != ESP_OK) return err;
    err = epd_wait_drive();
    if (err != ESP_OK) return err;
    const int64_t elapsed = s_diag.last_busy_wait_us;
    const int64_t expected = (int64_t)scans * period_us;
    /* Polling has one tick of jitter, especially on the one-scan recipes. */
    if (scans && (elapsed + 12000 < expected * 8 / 10 ||
                  elapsed > expected * 12 / 10 + 17000)) {
        ESP_LOGE(TAG, "custom waveform BUSY mismatch: observed=%lld expected=%lld us", elapsed, expected);
        return ESP_ERR_INVALID_RESPONSE;
    }
    ++s_diag.refresh_count;
    return ESP_OK;
}

static void epd_visible_physical_y_bounds(const display_rect_t *rect,
                                          uint16_t *y0, uint16_t *y1)
{
    *y0 = (uint16_t)physical_row(rect->y);
    *y1 = *y0;
    for (int row = 1; row < rect->height; ++row) {
        const uint16_t py = (uint16_t)physical_row(rect->y + row);
        if (py < *y0) *y0 = py;
        if (py > *y1) *y1 = py;
    }
}

static esp_err_t epd_set_visible_window(const display_rect_t *rect)
{
    if (!rect || rect->x < 0 || rect->y < 0 || rect->width <= 0 ||
        rect->height <= 0 || (rect->x & 3) || (rect->width & 3) ||
        rect->x > EPD_WIDTH - rect->width || rect->y > EPD_HEIGHT - rect->height) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint16_t x0 =
        (uint16_t)(EPD_WIDTH - rect->x - rect->width);
    const uint16_t x1 = (uint16_t)(x0 + rect->width - 1);
    uint16_t y0, y1;
    epd_visible_physical_y_bounds(rect, &y0, &y1);
    const uint8_t window[9] = {
        x0 >> 8, x0, x1 >> 8, x1, y0 >> 8, y0, y1 >> 8, y1, 1
    };
    return cmd_with_data(CMD_PTL, window, sizeof(window));
}

static esp_err_t epd_set_visible_physical_row(const display_rect_t *rect,
                                              uint16_t physical_y)
{
    const uint16_t x0 =
        (uint16_t)(EPD_WIDTH - rect->x - rect->width);
    const uint16_t x1 = (uint16_t)(x0 + rect->width - 1);
    const uint8_t window[9] = {
        x0 >> 8, x0, x1 >> 8, x1,
        physical_y >> 8, physical_y, physical_y >> 8, physical_y, 1
    };
    return cmd_with_data(CMD_PTL, window, sizeof(window));
}

static esp_err_t epd_write_bw_row(const display_rect_t *rect,
                                  uint16_t physical_y, uint8_t *line,
                                  size_t row_bytes)
{
    esp_err_t err = epd_set_visible_physical_row(rect, physical_y);
    if (err == ESP_OK) err = write_cmd(CMD_DTM);
    if (err != ESP_OK) return err;

    gpio_set_level(PIN_EPD_DC, 1);
    gpio_set_level(PIN_EPD_CS, 0);
    spi_transaction_t transaction = {
        .length = row_bytes * 8u,
        .tx_buffer = line,
    };
    err = spi_device_polling_transmit(s_spi, &transaction);
    gpio_set_level(PIN_EPD_CS, 1);
    return err;
}

static esp_err_t epd_update_bw_region(const display_rect_t *rect,
                                      epd_bw_region_row_fn render_row,
                                      void *ctx,
                                      epd_bw_update_phase_t phase)
{
    uint8_t line[EPD_WIDTH / 4];
    const size_t row_bytes = (size_t)rect->width / 4u;
    esp_err_t err = spi_device_acquire_bus(s_spi, portMAX_DELAY);
    if (err != ESP_OK) return err;
    for (int row = 0; row < rect->height; ++row) {
        const int native_y = rect->y + row;
        err = render_row(ctx, native_y, phase, line);
        if (err != ESP_OK) break;
        err = epd_write_bw_row(rect, (uint16_t)physical_row(native_y),
                               line, row_bytes);
        if (err != ESP_OK) break;
    }
    uint16_t y0, y1;
    epd_visible_physical_y_bounds(rect, &y0, &y1);
    for (int physical_y = y0; err == ESP_OK && physical_y <= y1; ++physical_y) {
        const int logical_y = logical_row_for_physical(physical_y);
        if (logical_y < 0) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        if (logical_y >= rect->y && logical_y < rect->y + rect->height) continue;

        /* Interleaving leaves rows inside the rectangular PTL window. Clear
         * their action RAM to no-op so stale actions cannot affect other UI. */
        memset(line, 0, row_bytes);
        err = epd_write_bw_row(rect, (uint16_t)physical_y, line, row_bytes);
    }
    spi_device_release_bus(s_spi);
    if (err != ESP_OK) return err;
    err = epd_set_visible_window(rect);
    return err == ESP_OK ? epd_checked_refresh(18, 8401) : err;
}

static esp_err_t epd_finish_powered(esp_err_t result)
{
    /* Normal completion and cancellation reach here with BUSY released.
     * On a controller timeout, leave recovery to the next full init. */
    if (epd_busy_level() == EPD_BUSY_READY_LEVEL) {
        const esp_err_t off = epd_power_off();
        if (off != ESP_OK && (result == ESP_OK || result == ESP_ERR_NOT_FINISHED)) {
            result = off;
        }
    }
    return result;
}

esp_err_t epd_partial_bw_update(const display_rect_t *visible_rect,
                                epd_bw_region_row_fn render_row, void *ctx)
{
    if (!s_psr_normal || !s_physical_frame || s_clock_hz > 20000000) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!visible_rect || !render_row || !s_bus_ready ||
        (visible_rect->x & 3) || (visible_rect->width & 3) ||
        visible_rect->x < 0 || visible_rect->y < 0 || visible_rect->width <= 0 ||
        visible_rect->height <= 0 || visible_rect->width > EPD_WIDTH ||
        visible_rect->height > EPD_HEIGHT ||
        visible_rect->x > EPD_WIDTH - visible_rect->width ||
        visible_rect->y > EPD_HEIGHT - visible_rect->height) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = epd_clock_profile_install();
    if (err != ESP_OK) {
        s_clock_profile_loaded = false;
        return err;
    }

    err = epd_power_on();
    if (err == ESP_OK) {
        err = epd_update_bw_region(visible_rect, render_row, ctx,
                                   EPD_BW_PHASE_WHITE);
    }
    if (err == ESP_OK) {
        err = epd_update_bw_region(visible_rect, render_row, ctx,
                                   EPD_BW_PHASE_BLACK);
    }
    err = epd_finish_powered(err);
    if (err != ESP_OK) {
        s_clock_profile_loaded = false;
        stage_fail(EPD_STAGE_REFRESH, err, "experimental calendar partial refresh");
    }
    return err;
}

/*
 * Transmit the MoInk A0 frame through one-row windows while rendering on
 * demand into the existing 16-row strip buffer.
 */
static esp_err_t epd_write_strips_padded(epd_strip_render_fn render, void *ctx, uint8_t padding)
{
    if (!s_bus_ready) return ESP_ERR_INVALID_STATE;
    s_diag.last_stage = EPD_STAGE_DATA;
    const int64_t started_us = esp_timer_get_time();
    (void)padding;

    static uint8_t line[EPD_BYTES_PER_LINE];
    esp_err_t err = spi_device_acquire_bus(s_spi, portMAX_DELAY);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_DATA, err, "acquire row bus");
        return err;
    }

    int cached_strip = -1;
    for (int scan = 0; scan < EPD_HEIGHT; ++scan) {
        int logical;
        int gate;
        if (s_rowmap == EPD_MAP_LINEAR) {
            logical = scan;
            gate = scan;
        } else {
            logical = EPD_HEIGHT - 1 - scan;
            if (s_rowmap == EPD_MAP_INTERLEAVE) {
                gate = scan < EPD_HEIGHT / 2
                    ? scan * 2
                    : 2 * (EPD_HEIGHT - scan) - 1;
            } else {
                gate = scan < EPD_HEIGHT / 2
                    ? scan * 2 + 1
                    : 2 * (EPD_HEIGHT - scan) - 2;
            }
        }

        const int strip_y = logical - logical % (int)EPD_STRIP_ROWS;
        if (strip_y != cached_strip) {
            epd_strip_begin(strip_y);
            if (render) {
                err = render(ctx, strip_y);
                if (err != ESP_OK) break;
            }
            cached_strip = strip_y;
        }

        pack_moink_a0_row(logical, line);
        const uint8_t window[9] = {
            0x00, 0x00,
            (uint8_t)((EPD_WIDTH - 1) >> 8), (uint8_t)(EPD_WIDTH - 1),
            (uint8_t)(gate >> 8), (uint8_t)gate,
            (uint8_t)(gate >> 8), (uint8_t)gate,
            0x01,
        };
        err = cmd_with_data(CMD_PTL, window, sizeof(window));
        if (err == ESP_OK) err = write_cmd(CMD_DTM);
        if (err != ESP_OK) break;

        gpio_set_level(PIN_EPD_DC, 1);
        gpio_set_level(PIN_EPD_CS, 0);
        err = spi_tx(line, sizeof(line));
        gpio_set_level(PIN_EPD_CS, 1);
        if (err != ESP_OK) break;
    }
    spi_device_release_bus(s_spi);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_DATA, err, "MoInk A0 row transfer");
        return err;
    }

    s_diag.frame_count++;
    s_diag.bytes_sent += EPD_FRAME_BYTES;
    s_diag.last_stage = EPD_STAGE_IDLE;
    s_diag.last_err = ESP_OK;
    ESP_LOGD(TAG, "MoInk A0 frame sent: %d rows, %u bytes total in %lld ms",
             EPD_HEIGHT, (unsigned)EPD_FRAME_BYTES,
             (esp_timer_get_time() - started_us) / 1000);
    return ESP_OK;
}

esp_err_t epd_write_strips(epd_strip_render_fn render, void *ctx)
{
    return epd_write_strips_padded(render, ctx, 0x55);
}

esp_err_t epd_write_line(int y, const uint8_t *line192)
{
    if (!s_bus_ready || y < 0 || y >= EPD_PHYS_HEIGHT) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t row[EPD_BYTES_PER_LINE];
    memcpy(row, line192, sizeof(row));
    reverse_moink_a0_row(row, sizeof(row));
    const uint16_t gate = (uint16_t)physical_row(y);
    uint8_t w[9] = {0x00, 0x00,
                    (EPD_WIDTH - 1) >> 8, (EPD_WIDTH - 1) & 0xFF,
                    gate >> 8, gate, gate >> 8, gate,
                    0x01};
    esp_err_t err = cmd_with_data(CMD_PTL, w, sizeof(w));
    if (err != ESP_OK) {
        return err;
    }
    err = write_cmd(CMD_DTM);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(PIN_EPD_DC, 1);
    gpio_set_level(PIN_EPD_CS, 0);
    err = spi_tx(row, sizeof(row));
    gpio_set_level(PIN_EPD_CS, 1);
    return err;
}

esp_err_t epd_power_on(void)
{
    s_diag.last_stage = EPD_STAGE_POWER_ON;
    esp_err_t err = write_cmd(CMD_PON);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_POWER_ON, err, "PON");
        return err;
    }
    err = epd_wait_busy(EPD_BUSY_TIMEOUT_MS);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_POWER_ON, err, "BUSY never released after PON");
        return err;
    }
    ESP_LOGI(TAG, "PON ok, BUSY released in %lld us",
             (long long)s_diag.last_busy_wait_us);
    return ESP_OK;
}

static bool should_cancel(epd_cancel_fn cancel)
{
    return cancel && cancel();
}

static esp_err_t epd_refresh_full(bool then_power_off, epd_cancel_fn cancel)
{
    s_diag.last_stage = EPD_STAGE_REFRESH;
    /* Restore the full A0 PTL after the final per-row window write. */
    esp_err_t err = s_physical_frame ? epd_set_full_window() : ESP_OK;
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_REFRESH, err, "restore full physical window");
        return err;
    }
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    const uint8_t zero = 0;
    err = cmd_with_data(CMD_DRF, &zero, 1);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_REFRESH, err, "DRF command");
        return err;
    }
    int64_t start = esp_timer_get_time();
    err = epd_wait_busy(EPD_BUSY_TIMEOUT_MS);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_REFRESH, err, "DRF BUSY cycle did not complete");
        return err;
    }
    ESP_LOGI(TAG, "refresh complete in %lld ms",
             (esp_timer_get_time() - start) / 1000);
    s_diag.refresh_count++;

    if (then_power_off) {
        return epd_power_off();
    }
    s_diag.last_stage = EPD_STAGE_IDLE;
    s_diag.last_err = ESP_OK;
    return ESP_OK;
}

esp_err_t epd_refresh(bool then_power_off)
{
    return epd_refresh_full(then_power_off, NULL);
}

esp_err_t epd_power_off(void)
{
    s_diag.last_stage = EPD_STAGE_POWER_OFF;
    const uint8_t zero = 0;
    esp_err_t err = cmd_with_data(CMD_POF, &zero, 1);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_POWER_OFF, err, "POF command");
        return err;
    }
    err = epd_wait_busy(EPD_BUSY_TIMEOUT_MS);
    if (err != ESP_OK) {
        stage_fail(EPD_STAGE_POWER_OFF, err, "BUSY never released after POF");
        return err;
    }
    s_diag.last_stage = EPD_STAGE_IDLE;
    s_diag.last_err = ESP_OK;
    return ESP_OK;
}

esp_err_t epd_sleep(void)
{
    s_diag.last_stage = EPD_STAGE_SLEEP;
    const uint8_t sleep_key = 0xA5;
    esp_err_t err = cmd_with_data(CMD_DSLP, &sleep_key, 1);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    return err;
}

esp_err_t epd_display_cancelable(epd_strip_render_fn render, void *ctx,
                                 epd_cancel_fn cancel)
{
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    const esp_err_t reset = epd_init();
    if (reset != ESP_OK) return reset;
    s_clock_profile_loaded = false;
    if (should_cancel(cancel)) return epd_finish_powered(ESP_ERR_NOT_FINISHED);
    esp_err_t err = epd_power_on();
    if (err == ESP_OK && should_cancel(cancel)) err = ESP_ERR_NOT_FINISHED;
    if (err == ESP_OK) err = epd_write_strips(render, ctx);
    if (err == ESP_OK) err = epd_refresh_full(false, cancel);
    return epd_finish_powered(err);
}

esp_err_t epd_display(epd_strip_render_fn render, void *ctx)
{
    return epd_display_cancelable(render, ctx, NULL);
}

typedef struct {
    epd_color_strip_fn render;
    void *ctx;
    int recipe;
} color_frame_t;

static esp_err_t render_color_frame(void *ctx, int y)
{
    const color_frame_t *frame = ctx;
    return frame->render(frame->ctx, y, frame->recipe);
}

static esp_err_t epd_r39_frame(epd_strip_render_fn render, void *ctx,
                               uint8_t padding, unsigned scans, unsigned period,
                               epd_cancel_fn cancel)
{
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    esp_err_t err = epd_write_strips_padded(render, ctx, padding);
    if (err == ESP_OK) err = epd_set_full_window();
    if (err != ESP_OK) return err;
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    return epd_checked_refresh(scans, period);
}

esp_err_t epd_display_r39(epd_color_strip_fn render, void *ctx, epd_cancel_fn cancel)
{
    if (!render || !s_physical_frame || !s_psr_normal || s_clock_hz > 20000000) {
        return ESP_ERR_INVALID_STATE;
    }
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    esp_err_t err = epd_init();
    if (err != ESP_OK) return err;
    if (should_cancel(cancel)) return epd_finish_powered(ESP_ERR_NOT_FINISHED);
    err = epd_power_on();
    if (err == ESP_OK) err = epd_r39_frame(NULL, NULL, 0x55, 0, 0, cancel);
    color_frame_t frame = {.render = render, .ctx = ctx, .recipe = -1};
    if (err == ESP_OK) err = epd_r39_frame(render_color_frame, &frame, 0x55, 0, 0, cancel);
    err = epd_finish_powered(err);
    if (err != ESP_OK) return err;
    if (should_cancel(cancel)) return ESP_ERR_NOT_FINISHED;
    err = epd_custom_registers(2);
    uint8_t previous_pll = 2;
    unsigned complete = 0;
    bool powered = false;
    for (unsigned recipe = 1; recipe < 64 && err == ESP_OK; ++recipe) {
        if ((recipe & 15) == 0) continue;
        if (should_cancel(cancel)) {
            err = ESP_ERR_NOT_FINISHED;
            break;
        }
        uint8_t pll, scans;
        if (!color_waveform_build_r39(s_custom_lut, sizeof(s_custom_lut), recipe, &pll, &scans)) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        if (pll != previous_pll) {
            err = cmd_with_data(CMD_PLL, &pll, 1);
            if (err == ESP_OK) esp_rom_delay_us(1000);
            previous_pll = pll;
        }
        if (err == ESP_OK) err = cmd_with_data(CMD_LUT, s_custom_lut, sizeof(s_custom_lut));
        if (err == ESP_OK && !powered) {
            powered = true;
            err = epd_power_on();
        }
        frame.recipe = (int)recipe;
        if (err == ESP_OK) err = epd_r39_frame(render_color_frame, &frame, 0, scans,
                                               pll == 2 ? 19733 : 8401, cancel);
        if (err == ESP_OK) ++complete;
        vTaskDelay(1);
    }
    if (powered) err = epd_finish_powered(err);
    ESP_LOGI(TAG, "R39 recipe updates: %u/60, %s", complete, esp_err_to_name(err));
    return err;
}
