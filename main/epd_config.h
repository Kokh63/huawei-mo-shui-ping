/*
 * 3.98 inch 4-colour (black / white / yellow / red) e-paper on ESP32-C3.
 *
 * The panel driver follows MoInk A0 reset, initialization, transfer and
 * refresh sequencing. The application renders 768x552 2bpp frames.
 */
#ifndef EPD_CONFIG_H
#define EPD_CONFIG_H

#include "driver/gpio.h"
#include "driver/spi_master.h"

/* ---------------------------------------------------------------- panel ---- */

#define EPD_WIDTH            768
#define EPD_HEIGHT           552
/* 2 bits per pixel, packed 4 pixels per byte, leftmost pixel in bits 7:6. */
#define EPD_BYTES_PER_LINE   (EPD_WIDTH / 4)          /* 192 */
#define EPD_FRAME_BYTES      (EPD_BYTES_PER_LINE * EPD_HEIGHT) /* 105984 */

/*
 * MoInk A0 uses a 768x552 transfer window and maps the 552 logical rows onto
 * the panel's interleaved gate order.
 */
#define EPD_PHYS_WIDTH       EPD_WIDTH
#define EPD_PHYS_HEIGHT      EPD_HEIGHT
#define EPD_PHYS_BYTES_PER_LINE (EPD_PHYS_WIDTH / 4)             /* 192 */
#define EPD_PHYS_FRAME_BYTES (EPD_PHYS_BYTES_PER_LINE * EPD_PHYS_HEIGHT)
/* A0 transfers the visible image without physical-frame padding. */
#define EPD_PHYS_X_OFFSET    0
#define EPD_PHYS_Y_OFFSET    0

_Static_assert(EPD_PHYS_WIDTH == 768 && EPD_PHYS_HEIGHT == 552,
               "MoInk A0 transfer geometry must remain 768x552");
_Static_assert(EPD_PHYS_BYTES_PER_LINE == 192 && EPD_PHYS_FRAME_BYTES == 105984,
               "MoInk A0 frame must be 552 rows of 192 bytes");
_Static_assert(EPD_PHYS_X_OFFSET == 0 && EPD_PHYS_Y_OFFSET == 0,
               "MoInk A0 frame must not be padded");
_Static_assert((EPD_PHYS_X_OFFSET % 4) == 0,
               "A0 image offset must be byte aligned");

/* --------------------------------------------------------------- pinout ---- */
/* As wired on this board. */
#define PIN_EPD_DIN          3   /* MOSI */
#define PIN_EPD_SCK          4   /* SCLK */
#define PIN_EPD_CS           5
#define PIN_EPD_DC           6
#define PIN_EPD_RST          7
#define PIN_EPD_BUSY         10
/* No MISO: the panel is write-only. */

/* ------------------------------------------------------------ spi timing --- */
/* Match the proven MoInk A0 timing: use a conservative 4 MHz SPI clock. */
#define EPD_SPI_HOST         SPI2_HOST
#define EPD_SPI_HZ           (4 * 1000 * 1000)
#define EPD_SPI_MAX_XFER     4096

/* ---------------------------------------------------------------- colour --- */
/* 2-bit codes are defined by the panel; do not permute without a visual test. */
#define EPD_COLOR_BLACK      0x00u
#define EPD_COLOR_WHITE      0x01u
#define EPD_COLOR_YELLOW     0x02u
#define EPD_COLOR_RED        0x03u

/* ------------------------------------------------------------- pin levels -- */
/* MoInk A0 BUSY is active low: HIGH == ready, LOW == busy. */
#define EPD_BUSY_READY_LEVEL 1

/* Generous: a full four-colour refresh on this panel takes seconds. */
#define EPD_BUSY_TIMEOUT_MS  45000
/* BUSY must be released after reset. MoInk A0 allows 10 seconds before
 * declaring a reset failure, which also accommodates slower panel startups. */
#define EPD_RESET_BUSY_MS    10000

#endif /* EPD_CONFIG_H */
