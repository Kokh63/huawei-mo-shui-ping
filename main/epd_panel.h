/*
 * MoInk A0 4-colour panel driver adapted to the application's 2bpp strip
 * framebuffer and local black/white refresh API.
 */
#ifndef EPD_PANEL_H
#define EPD_PANEL_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <inttypes.h>
#include "display/rotation.h"

#include "epd_config.h"
#include "esp_err.h"

/* ---------------------------------------------------------------- stages --- */
/* Every bring-up stage is observable over the serial console so that a silent
 * panel can be localised to wiring, bus, controller or RAM. */
typedef enum {
    EPD_STAGE_IDLE = 0,
    EPD_STAGE_BUS_UP,
    EPD_STAGE_RESET,
    EPD_STAGE_BUSY_RELEASE,
    EPD_STAGE_REGISTERS,
    EPD_STAGE_POWER_ON,
    EPD_STAGE_DATA,
    EPD_STAGE_REFRESH,
    EPD_STAGE_POWER_OFF,
    EPD_STAGE_SLEEP,
} epd_stage_t;

/* ------------------------------------------------------------ diagnostics -- */
typedef struct {
    epd_stage_t last_stage;        /* stage reached before the last failure */
    esp_err_t   last_err;          /* ESP_OK when the last operation succeeded */
    int         busy_level_at_boot;/* BUSY sampled before any SPI activity */
    int         busy_loop_count;   /* poll iterations during the last wait */
    int64_t     last_busy_wait_us; /* duration of the last BUSY wait */
    int         refresh_count;     /* successful DISPLAY_REFRESH operations */
    int         busy_timeouts;     /* BUSY waits that hit the timeout */
    int         frame_count;       /* frames pushed into panel RAM */
    uint64_t    bytes_sent;        /* pixel bytes clocked out of the SPI bus */
    int         last_data_flag;    /* legacy DSP diagnostic; unused by MoInk A0 */
    int         last_dsp_value;    /* legacy DSP diagnostic; unused by MoInk A0 */
} epd_diag_t;

/* Legacy transfer modes retained for console/API compatibility. */
typedef enum {
    EPD_XFER_CHUNK = 0,   /* legacy option; ignored by the A0 driver */
    EPD_XFER_LINE,        /* legacy option; ignored by the A0 driver */
    EPD_XFER_BYTE,        /* legacy option; ignored by the A0 driver */
    EPD_XFER_CONTINUOUS,  /* legacy option; ignored by the A0 driver */
} epd_xfer_mode_t;

/* Legacy frame modes retained for console/API compatibility. */
typedef enum {
    EPD_FRAME_SWEEP = 0,  /* stream the whole frame after one window setup */
    EPD_FRAME_PER_LINE,   /* set a one-row window, then that row's 192 bytes */
} epd_frame_mode_t;

void epd_set_xfer_mode(epd_xfer_mode_t mode);
epd_xfer_mode_t epd_xfer_mode(void);
const char *epd_xfer_mode_name(epd_xfer_mode_t mode);

void epd_set_frame_mode(epd_frame_mode_t mode);
epd_frame_mode_t epd_frame_mode(void);
const char *epd_frame_mode_name(epd_frame_mode_t mode);

/*
 * Physical row mapping. LINEAR preserves the controller's sequential rows.
 * INTERLEAVE/INTERLEAVE2 apply the A0 half-screen gate order to full-frame
 * streaming and per-row local writes.
 */
typedef enum {
    EPD_MAP_LINEAR = 0,
    EPD_MAP_INTERLEAVE,
    EPD_MAP_INTERLEAVE2,
} epd_rowmap_t;

void epd_set_rowmap(epd_rowmap_t map);
epd_rowmap_t epd_rowmap(void);
const char *epd_rowmap_name(epd_rowmap_t map);

/* Compatibility flag; the MoInk A0 path always transfers 768x552 without padding. */
void epd_set_physical_frame(bool enabled);
bool epd_physical_frame(void);

/* Legacy compatibility API; MoInk A0 does not support R11H/DSP. */
esp_err_t epd_data_stop(bool *data_flag);

/* Legacy compatibility API; data-stop is always disabled. */
void epd_set_data_stop(bool enabled);
bool epd_data_stop_enabled(void);

/* MoInk A0 default PSR direction is 0x0B; changes take effect after re-init. */
void epd_set_psr_normal(bool normal);
bool epd_psr_normal(void);

/* Legacy compatibility API; MoInk A0 always sends rows. */
void epd_set_column_major(bool enabled);
bool epd_column_major(void);

/* Compatibility API; MoInk A0 supports one initialization sequence. */
void epd_set_init_variant(bool variant);
bool epd_init_variant(void);

/* Legacy compatibility flag; the MoInk A0 driver always uses its row map. */
void epd_set_interleaved(bool enabled);
bool epd_interleaved(void);

/* SPI clock, so a bus that is too fast for the board can be ruled out. */
void epd_set_clock_hz(uint32_t hz);
uint32_t epd_clock_hz(void);

/*
 * Shift the whole frame by n pixels along x while transmitting. If a defective
 * region moves with the content it is a data/addressing problem; if it stays
 * at the same physical place it is a panel or waveform problem.
 */
void epd_set_x_offset(int offset);
int epd_x_offset(void);

/* Compatibility switch; the A0 implementation always programs each row window. */
void epd_set_partial_window_mode(bool enabled);
bool epd_partial_window_mode(void);

/* ------------------------------------------------------------------- api --- */

/* Bring up GPIO and the SPI bus. Does not touch the panel. */
esp_err_t epd_bus_init(void);

/* Hardware reset and register programming. */
esp_err_t epd_init(void);

/* Allocate the framebuffer. Required before any fb_* call. */
esp_err_t epd_fb_alloc(void);

/* --------------------------------------------------------------- strip ---- */
/* The framebuffer is a single 16-row strip. A render callback fills each
 * active strip in native coordinates, then the panel streams it. */
#define EPD_STRIP_ROWS 16u

/* 条带生命周期：渲染器对每个 16 行条带调用 begin -> 绘制 -> flush。 */
typedef esp_err_t (*epd_strip_render_fn)(void *ctx, int y0);
typedef enum {
    EPD_BW_PHASE_WHITE,
    EPD_BW_PHASE_BLACK,
} epd_bw_update_phase_t;
typedef esp_err_t (*epd_bw_region_row_fn)(void *ctx, int native_y,
                                          epd_bw_update_phase_t phase,
                                          uint8_t *actions);
void epd_strip_begin(int y0);
bool epd_strip_active(void);
/* Packed native rows for the current callback, each EPD_BYTES_PER_LINE bytes. */
uint8_t *epd_strip_pixels(void);
void epd_strip_copy(const uint8_t *src, size_t src_stride, int rows);
esp_err_t epd_write_strips(epd_strip_render_fn render, void *ctx);

/* ---------------------------------------------------------------- draw --- */
void epd_fb_fill(uint8_t color);
void epd_fb_set_pixel(int x, int y, uint8_t color);
void epd_fb_hline(int x0, int x1, int y, uint8_t color);
void epd_fb_vline(int x, int y0, int y1, uint8_t color);
void epd_fb_rect(int x, int y, int w, int h, uint8_t color);
void epd_fb_rect_fill(int x, int y, int w, int h, uint8_t color);
void epd_fb_rect_fill_frame(int x, int y, int w, int h, uint8_t color, int thickness);
void epd_fb_char(int x, int y, char c, uint8_t color, int scale);

/* ---------------------------------------------------------------- update --- */
/* Push one display line through a one-row MoInk A0 window. */
esp_err_t epd_write_line(int y, const uint8_t *line192);

/* Refresh data already written to the panel RAM, optionally powering it off. */
esp_err_t epd_refresh(bool then_power_off);
esp_err_t epd_power_on(void);
esp_err_t epd_power_off(void);
esp_err_t epd_sleep(void);

/* Wait for BUSY to reach EPD_BUSY_READY_LEVEL. */
esp_err_t epd_wait_busy(uint32_t timeout_ms);

/* Refresh the panel from the current framebuffer, end to end. */
esp_err_t epd_display(epd_strip_render_fn render, void *ctx);
/* Checked between complete SPI transfers and before starting a waveform.
 * A superseded frame powers down and returns ESP_ERR_NOT_FINISHED. */
typedef bool (*epd_cancel_fn)(void);
esp_err_t epd_display_cancelable(epd_strip_render_fn render, void *ctx,
                                 epd_cancel_fn cancel);
/*
 * Clear the ROI to white, then redraw its black pixels using R27 profile 27.
 * Interleaved rows inside the physical window are written as no-op actions.
 */
esp_err_t epd_partial_bw_update(const display_rect_t *visible_rect,
                                epd_bw_region_row_fn render_row, void *ctx);
/* Calls render with -1 for factory colours, otherwise with a recipe mask ID. */
typedef esp_err_t (*epd_color_strip_fn)(void *ctx, int y, int recipe);
esp_err_t epd_display_r39(epd_color_strip_fn render, void *ctx, epd_cancel_fn cancel);

const epd_diag_t *epd_diag(void);
const char *epd_stage_name(epd_stage_t stage);
int epd_busy_level(void);

#endif /* EPD_PANEL_H */
