#include "ui_app.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "epd_panel.h"
#include "font_bitmap.h"
#include "manual_canvas.h"
#include "ntp_manager.h"
#include "photo_store.h"

static ui_app_state_t current;
static const char *const WEEKDAYS_CN[] = {
    "一", "二", "三", "四", "五", "六", "日",
};

enum {
    DAY_WORKDAY = 0,
    DAY_WEEKEND = 1,
    DAY_HOLIDAY = 2,
    DAY_WORK_SHIFT = 3,
};

typedef struct {
    int year;
    int month;
    int first_day;
    int last_day;
    const char *name;
} holiday_range_t;

static const holiday_range_t HOLIDAY_RANGES[] = {
    {2026, 1, 1, 1, "元旦"},
    {2026, 2, 15, 23, "春节"},
    {2026, 4, 4, 6, "清明"},
    {2026, 5, 1, 5, "劳动"},
    {2026, 6, 19, 21, "端午"},
    {2026, 9, 25, 27, "中秋"},
    {2026, 10, 1, 7, "国庆"},
};

static const holiday_range_t SHIFT_WORKDAYS[] = {
    {2026, 2, 14, 14, "调休"},
    {2026, 2, 28, 28, "调休"},
    {2026, 4, 26, 26, "调休"},
    {2026, 5, 9, 9, "调休"},
    {2026, 9, 20, 20, "调休"},
    {2026, 10, 10, 10, "调休"},
};

static void use_build_date(struct tm *date)
{
    static const char *const months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    char month[4] = {0};
    int day = 1;
    int year = 2026;
    if (sscanf(__DATE__, "%3s %d %d", month, &day, &year) != 3) return;
    for (int i = 0; i < 12; ++i) {
        if (strcmp(month, months[i]) == 0) {
            memset(date, 0, sizeof(*date));
            date->tm_mon = i;
            date->tm_mday = day;
            date->tm_year = year - 1900;
            date->tm_hour = 12;
            mktime(date);
            return;
        }
    }
}

static int month_days(const struct tm *date)
{
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30,
                                   31, 31, 30, 31, 30, 31};
    if (!date || date->tm_mon < 0 || date->tm_mon > 11) return 31;
    if (date->tm_mon != 1) return days[date->tm_mon];
    const int year = date->tm_year + 1900;
    return (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 29 : 28;
}

static int weekday_monday_first(const struct tm *date)
{
    struct tm first = *date;
    first.tm_mday = 1;
    first.tm_hour = 12;
    mktime(&first);
    return (first.tm_wday + 6) % 7;
}

static int weekday_index_monday_first(const struct tm *date)
{
    return (date->tm_wday + 6) % 7;
}

static bool in_range(const holiday_range_t *range, int year, int month, int day)
{
    return range->year == year && range->month == month + 1 &&
           day >= range->first_day && day <= range->last_day;
}

static int day_kind(int year, int month, int day, int monday_weekday)
{
    for (size_t i = 0; i < sizeof(SHIFT_WORKDAYS) / sizeof(SHIFT_WORKDAYS[0]); ++i) {
        if (in_range(&SHIFT_WORKDAYS[i], year, month, day)) return DAY_WORK_SHIFT;
    }
    for (size_t i = 0; i < sizeof(HOLIDAY_RANGES) / sizeof(HOLIDAY_RANGES[0]); ++i) {
        if (in_range(&HOLIDAY_RANGES[i], year, month, day)) return DAY_HOLIDAY;
    }
    return monday_weekday >= 5 ? DAY_WEEKEND : DAY_WORKDAY;
}

static const char *date_kind_label(const struct tm *date)
{
    const int weekday = weekday_index_monday_first(date);
    switch (day_kind(date->tm_year + 1900, date->tm_mon, date->tm_mday, weekday)) {
    case DAY_HOLIDAY: return "节假日";
    case DAY_WORK_SHIFT: return "调休工作日";
    case DAY_WEEKEND: return "周末休息";
    default: return "工作日";
    }
}

static void draw_rule(const manual_canvas_t *canvas, int32_t x, int32_t y, int32_t width)
{
    manual_canvas_line(canvas, x, y, x + width - 1, y, MANUAL_COLOR_BLACK);
}

static void draw_date_hero(const manual_canvas_t *canvas, int32_t x, int32_t y,
                          const struct tm *date)
{
    char month[32], day[12], weekday[24];
    snprintf(month, sizeof(month), "%04d年 %02d月", date->tm_year + 1900, date->tm_mon + 1);
    snprintf(day, sizeof(day), "%02u", (unsigned)date->tm_mday);
    snprintf(weekday, sizeof(weekday), "星期%s", WEEKDAYS_CN[weekday_index_monday_first(date)]);
    manual_canvas_text_utf8(canvas, x, y, month, MANUAL_COLOR_BLACK, 1);
    manual_canvas_number(canvas, x, y + 43, day, 93, MANUAL_COLOR_RED);
    manual_canvas_text_utf8(canvas, x + 147, y + 53, weekday, MANUAL_COLOR_BLACK, 1);
    manual_canvas_text_compact(canvas, x + 148, y + 99, date_kind_label(date), MANUAL_COLOR_BLACK);
}

static void draw_weather(const manual_canvas_t *canvas, int32_t x, int32_t y, int32_t width)
{
    manual_canvas_text_medium(canvas, x, y, "实时天气", MANUAL_COLOR_BLACK);
    manual_canvas_weather_icon(canvas, x + width - 68, y + 28, current.weather_condition);

    if (current.weather_summary[0]) {
        char temperature[8];
        const int value = current.temperature_c10;
        const unsigned magnitude = (unsigned)(value < 0 ? -value : value);
        snprintf(temperature, sizeof(temperature), "%s%u.%u",
                 value < 0 ? "-" : "", magnitude / 10u, magnitude % 10u);
        const int end = manual_canvas_number(canvas, x, y + 32, temperature, 43, MANUAL_COLOR_RED);
        manual_canvas_rect(canvas, end + 1, y + 32, 5, 5, MANUAL_COLOR_RED);
        manual_canvas_text_medium(canvas, end + 9, y + 33, "C", MANUAL_COLOR_RED);
    } else {
        manual_canvas_number(canvas, x, y + 32, "--", 43, MANUAL_COLOR_BLACK);
    }
    const char *summary = current.weather_summary[0] ? current.weather_summary :
        current.weather_configured ? "等待天气更新" : "请在App设置";
    manual_canvas_t area = *canvas;
    manual_canvas_clip_rect(&area, x, y + 96, width, 22);
    manual_canvas_text_medium(&area, x, y + 96, summary, MANUAL_COLOR_BLACK);
    manual_canvas_text_compact(canvas, x, y + 131,
                               current.weather_stale ? "和风天气 · 数据过期" : "和风天气",
                               MANUAL_COLOR_BLACK);
}

static void draw_status_footer(const manual_canvas_t *canvas, int32_t x,
                               int32_t y, bool time_valid)
{
    manual_canvas_wifi_icon(canvas, x, y + 1, current.wifi_connected,
                            current.wifi_connected ? MANUAL_COLOR_BLACK :
                                                     MANUAL_COLOR_RED,
                            1);
    manual_canvas_text_compact(canvas, x + 20, y,
                               current.wifi_connected ? "在线" : "离线",
                               current.wifi_connected ? MANUAL_COLOR_BLACK :
                                                        MANUAL_COLOR_RED);
    manual_canvas_text_compact(canvas, x + 78, y,
                               current.ntp_synced ? "已同步" : time_valid ? "本地时间" : "未同步",
                               time_valid ? MANUAL_COLOR_BLACK : MANUAL_COLOR_YELLOW);
}

static void draw_calendar_grid(const manual_canvas_t *canvas, const struct tm *date,
                               int32_t x, int32_t y, int32_t width, int32_t bottom)
{
    const int days = month_days(date);
    const int first = weekday_monday_first(date);
    const int weeks = (first + days + 6) / 7;
    const int year = date->tm_year + 1900;
    const int32_t cell_width = width / 7;
    const int32_t body_y = y + 36;
    const int32_t cell_height = (bottom - body_y) / weeks;

    for (int col = 0; col < 7; ++col) {
        manual_canvas_text_medium(canvas, x + col * cell_width + cell_width / 2 - 10,
                                  y, WEEKDAYS_CN[col], col >= 5 ? MANUAL_COLOR_RED : MANUAL_COLOR_BLACK);
    }
    for (int row = 0; row < weeks; ++row) {
        draw_rule(canvas, x, body_y + row * cell_height, cell_width * 7);
    }

    for (int day = 1; day <= days; ++day) {
        const int offset = first + day - 1;
        const int col = offset % 7;
        const int row = offset / 7;
        const int32_t center = x + col * cell_width + cell_width / 2;
        const int32_t number_y = body_y + row * cell_height + (cell_height - 51) / 2;
        const int kind = day_kind(year, date->tm_mon, day, col);
        const bool today = day == date->tm_mday;
        if (today) {
            manual_canvas_rect_fill(canvas, center - 24, number_y - 3, 48, 35, MANUAL_COLOR_YELLOW);
            manual_canvas_rect_fill(canvas, center - 21, number_y - 6, 42, 41, MANUAL_COLOR_YELLOW);
        }

        char digits[12];
        snprintf(digits, sizeof(digits), "%u", (unsigned)day);
        const int number_width = day >= 10 ? 38 : 18;
        const uint8_t ink = !today && (kind == DAY_HOLIDAY || col >= 5)
            ? MANUAL_COLOR_RED : MANUAL_COLOR_BLACK;
        manual_canvas_number(canvas, center - number_width / 2, number_y, digits, 28, ink);
        if (kind == DAY_HOLIDAY || kind == DAY_WORK_SHIFT) {
            manual_canvas_text_compact(canvas, center - 8, number_y + 37,
                                       kind == DAY_HOLIDAY ? "休" : "班", ink);
        }
    }
}

static void draw_plan(const manual_canvas_t *canvas, int32_t x, int32_t y,
                      int32_t width, bool with_photo)
{
    char plan[64];
    snprintf(plan, sizeof(plan), "今日计划  %s", current.today_plan[0] ? current.today_plan : "无");
    manual_canvas_t area = *canvas;
    manual_canvas_clip_rect(&area, x, y, width - (with_photo ? 94 : 0), 20);
    manual_canvas_text_medium(&area, x, y, plan, MANUAL_COLOR_BLACK);
    if (with_photo) {
        char photo[24];
        snprintf(photo, sizeof(photo), "相框 %u", current.photo_slot + 1u);
        manual_canvas_text_compact(canvas, x + width - 68, y + 2, photo, MANUAL_COLOR_BLACK);
    }
}

static void draw_calendar_landscape(const manual_canvas_t *canvas,
                                    const struct tm *date, bool time_valid)
{
    const int margin = 22;
    const int side_width = 250;
    const int divider = margin + side_width + 16;
    const int grid_x = divider + 20;
    const int footer_y = canvas->height - 48;
    draw_date_hero(canvas, margin, 31, date);
    draw_rule(canvas, margin, 201, side_width);
    draw_weather(canvas, margin, 232, side_width);
    draw_status_footer(canvas, margin, footer_y - 45, time_valid);

    manual_canvas_line(canvas, divider, 32, divider, footer_y - 22, MANUAL_COLOR_BLACK);
    draw_calendar_grid(canvas, date, grid_x, 33, canvas->width - margin - grid_x, footer_y - 17);
    draw_rule(canvas, margin, footer_y - 5, canvas->width - margin * 2);
    draw_plan(canvas, margin, footer_y + 9, canvas->width - margin * 2, false);
}

static void draw_calendar_portrait(const manual_canvas_t *canvas,
                                   const struct tm *date, bool time_valid)
{
    const int margin = 22;
    const int divider = canvas->width / 2;
    const int weather_x = divider + 20;
    const int width = canvas->width - margin * 2;
    const int footer_y = canvas->height - 80;
    draw_date_hero(canvas, margin, 33, date);
    manual_canvas_line(canvas, divider, 34, divider, 224, MANUAL_COLOR_BLACK);
    draw_weather(canvas, weather_x, 34, canvas->width - margin - weather_x);

    draw_rule(canvas, margin, 225, width);
    draw_calendar_grid(canvas, date, margin, 238, width, footer_y - 18);
    draw_rule(canvas, margin, footer_y, width);
    draw_plan(canvas, margin, footer_y + 14, width, false);
    draw_status_footer(canvas, margin, footer_y + 48, time_valid);
}


/* Stored files already use the native 768x552 packed pixel order. */
static esp_err_t draw_r39_strip(void *ctx, int y0, int recipe)
{
    static const uint8_t recipes[] = {0,16,17,18,21,25,32,34,37,40,41,44,46,48,49,60};
    static const uint8_t family_ink[] = {1,0,2,3};
    _Static_assert(EPD_STRIP_ROWS % PHOTO_STORE_R39_DOT == 0, "R39 strips must start at a dot boundary");
    photo_store_reader_t *photo = ctx;
    const int dot = photo->length == PHOTO_STORE_NATIVE_BYTES ? 1 : PHOTO_STORE_R39_DOT;
    const size_t stride = EPD_WIDTH / (dot * 2);
    uint8_t indices[EPD_WIDTH / 2];
    uint8_t wires[16];
    for (unsigned i = 0; i < 16; ++i) {
        wires[i] = recipe < 0 ? family_ink[recipes[i] / 16] : recipes[i] == recipe;
    }
    int rows = EPD_HEIGHT - y0;
    if (rows > (int)EPD_STRIP_ROWS) rows = EPD_STRIP_ROWS;
    uint8_t *pixels = epd_strip_pixels();
    for (int y = 0; y < rows; y += dot) {
        const size_t offset = (size_t)(y0 + y) / dot * stride;
        const esp_err_t err = photo_store_read_reader(photo, offset, indices, stride);
        if (err != ESP_OK) return err;
        uint8_t *row = pixels + (size_t)y * EPD_BYTES_PER_LINE;
        if (dot == 1) {
            for (int x = 0; x < EPD_BYTES_PER_LINE; ++x) {
                const uint8_t a = indices[2 * x], b = indices[2 * x + 1];
                row[x] = (wires[a >> 4] << 6) | (wires[a & 15] << 4) |
                         (wires[b >> 4] << 2) | wires[b & 15];
            }
        } else {
            for (int x = 0; x < EPD_BYTES_PER_LINE; ++x) {
                const uint8_t packed = indices[x / 2];
                row[x] = 0x55u * wires[x & 1 ? packed & 15 : packed >> 4];
            }
            for (int repeat = 1; repeat < dot; ++repeat) {
                memcpy(row + repeat * EPD_BYTES_PER_LINE, row, EPD_BYTES_PER_LINE);
            }
        }
    }
    return ESP_OK;
}

static esp_err_t draw_photo_strip(photo_store_reader_t *photo, int y0)
{
    _Static_assert(PHOTO_STORE_WIDTH == EPD_WIDTH && PHOTO_STORE_HEIGHT == EPD_HEIGHT,
                   "Stored photos must match the native EPD pixel dimensions");
    if (!photo->open) return ESP_OK;  /* The strip is already white. */
    int rows = EPD_HEIGHT - y0;
    if (rows > (int)EPD_STRIP_ROWS) rows = (int)EPD_STRIP_ROWS;
    const esp_err_t err = photo->length != PHOTO_STORE_BYTES ?
        draw_r39_strip(photo, y0, -1) :
        photo_store_read_reader(photo, (size_t)y0 * EPD_BYTES_PER_LINE,
                                epd_strip_pixels(), (size_t)rows * EPD_BYTES_PER_LINE);
    return err;
}

void ui_app_init(void)
{
    memset(&current, 0, sizeof(current));
    current.mode = UI_MODE_CALENDAR;
}

void ui_app_set_state(const ui_app_state_t *state)
{
    if (!state) return;
    current = *state;
}

ui_mode_t ui_app_mode(void)
{
    return current.mode;
}

typedef struct {
    manual_canvas_t canvas;
    struct tm local;
    bool time_valid;
    photo_store_reader_t photo;
} ui_render_ctx_t;

static esp_err_t ui_draw_strip(void *ctx, int y0)
{
    ui_render_ctx_t *uc = (ui_render_ctx_t *)ctx;
    const manual_canvas_t *canvas = &uc->canvas;

    if (current.mode == UI_MODE_PHOTO) return draw_photo_strip(&uc->photo, y0);

    manual_canvas_clip_rows(&uc->canvas, y0, EPD_STRIP_ROWS);
    if (canvas->width >= 600) {
        draw_calendar_landscape(canvas, &uc->local, uc->time_valid);
    } else {
        draw_calendar_portrait(canvas, &uc->local, uc->time_valid);
    }
    return ESP_OK;
}

esp_err_t ui_app_render(epd_cancel_fn cancel)
{
    ui_render_ctx_t uc = {0};
    const display_rotation_t rotation =
        (display_rotation_t)((current.rotation & 0x03u) * 90u);
    if (!manual_canvas_init(&uc.canvas, rotation)) return ESP_ERR_INVALID_ARG;
    if (current.mode == UI_MODE_PHOTO) {
        const esp_err_t err = photo_store_open_reader(current.photo_slot, &uc.photo);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) return err;
    }

    time_t timestamp = time(NULL);
    struct tm local = {0};
    const bool time_valid = timestamp >= NTP_MIN_VALID_UNIX &&
                            localtime_r(&timestamp, &local) != NULL;
    if (!time_valid) use_build_date(&local);
    uc.local = local;
    uc.time_valid = time_valid;

    const bool use_r39 = uc.photo.open && uc.photo.length != PHOTO_STORE_BYTES &&
                         current.experimental_color_gray;
    const esp_err_t err = use_r39 ? epd_display_r39(draw_r39_strip, &uc.photo, cancel) :
                                   epd_display_cancelable(ui_draw_strip, &uc, cancel);
    photo_store_close_reader(&uc.photo);
    return err;
}
