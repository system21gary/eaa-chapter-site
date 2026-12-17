/*
 * Mom's Radar · the Weather window (Solihull), the one that shows first:
 *
 *   +-------------+----------------------------+
 *   |  analogue   | Tuesday 15                 |
 *   |   clock     | December                   |
 *   |             | Afternoon, 3:42 pm         |
 *   |             | [sun]  11°  Cloudy         |
 *   |             | Feels like 8°. Breezy      |
 *   +-------------+--------+-------------------+
 *   |  Today      | Tomorrow | Thursday        |
 *   |  [picture]  | [picture]| [picture]       |
 *   |  12° / 5°   | ...      | ...             |
 *   |  Rain       |          |                 |
 *   +-------------+----------+-----------------+
 *
 * Words, not numbers, wherever words will do. The forecast comes from
 * forecast.c (Open-Meteo, the Met Office's model), every 30 minutes.
 *
 * Holding the clock for a second changes it (a quick tap does nothing, so
 * no accidents): analogue, then digital ("3:42 pm", always 12-hour), then
 * the big clock over the whole screen (the night clock, not dimmed by day;
 * a 1-second hold on it comes back here, analogue). Analogue or digital is
 * kept over a power cut; every start opens on Weather.
 *
 * Hidden: a finger held on the clock for 10 seconds (from the analogue
 * clock: it turns digital after 1 s and the hold goes on; the digital one
 * goes big and the hold stops) starts the phone Wi-Fi setup (the QR code), for a new router or a new house. Nothing
 * shows for the first 4 seconds, then a countdown; letting go stops it.
 * The old Wi-Fi is kept: setup not finished in 15 minutes, back to it.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "forecast.h"
#include "ui.h"

#define CARDS 3
#define CARD_W ((WIN_W - 16) / CARDS)       /* 208: three across the window, 8 px apart */
#define C_CARD lv_color_hex(0x14213a)

static forecast_t *fc;                       /* in PSRAM: the latest copy */
static lv_obj_t *face, *ny_l, *day_l, *date_l, *part_l, *now_icon, *temp_l, *words_l, *feels_l, *old_l;
static lv_obj_t *hold_l;                     /* the countdown over the clock */
static const char *TAG = "home";
#define HOLD_S      10                       /* hold the clock this long: Wi-Fi setup */
#define HOLD_QUIET  4                        /* ... silent for the first seconds */
#define CHANGE_MS   1000                     /* hold this long: the next clock */
static lv_obj_t *card_name[CARDS], *card_icon[CARDS], *card_temp[CARDS], *card_words[CARDS], *card_more[CARDS];

/* --- Little weather pictures, drawn (no image files) -------------------------------- */
static void circle(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y, lv_coord_t r, lv_color_t c)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = c;
    lv_area_t a = { x - r, y - r, x + r, y + r };
    lv_draw_rect(ctx, &d, &a);
}

static void line(lv_draw_ctx_t *ctx, lv_coord_t x1, lv_coord_t y1, lv_coord_t x2, lv_coord_t y2, int w, lv_color_t c)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.width = w;
    d.round_start = d.round_end = 1;
    lv_point_t a = { x1, y1 }, b = { x2, y2 };
    lv_draw_line(ctx, &d, &a, &b);
}

static void sun(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y, lv_coord_t r)
{
    lv_color_t c = lv_palette_main(LV_PALETTE_AMBER);
    for (int i = 0; i < 8; i++) {
        float a = i * (float)M_PI / 4;
        line(ctx, x + (lv_coord_t)(cosf(a) * r * 1.35f), y + (lv_coord_t)(sinf(a) * r * 1.35f),
             x + (lv_coord_t)(cosf(a) * r * 1.8f), y + (lv_coord_t)(sinf(a) * r * 1.8f), r > 10 ? 4 : 3, c);
    }
    circle(ctx, x, y, r, c);
}

static void cloud(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y, lv_coord_t s, lv_color_t c)
{                                            /* x, y: the middle of its flat bottom; s: its width */
    circle(ctx, x - s / 4, y - s / 6, s / 4, c);
    circle(ctx, x + s / 10, y - s / 4, s * 3 / 10, c);
    circle(ctx, x + s / 3, y - s / 7, s / 6, c);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = s / 8;
    d.bg_color = c;
    lv_area_t a = { x - s / 2, y - s / 4, x + s / 2, y };
    lv_draw_rect(ctx, &d, &a);
}

static void icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    int kind = (int)(intptr_t)lv_obj_get_user_data(o);
    if (kind < 0) return;
    lv_area_t box;
    lv_obj_get_coords(o, &box);
    lv_coord_t s = lv_area_get_width(&box), x = box.x1, y = box.y1, cx = x + s / 2;
    lv_color_t grey = lv_color_hex(0xcfd8dc), dark = lv_color_hex(0x78909c), blue = lv_palette_lighten(LV_PALETTE_BLUE, 1);
    lv_coord_t base = y + s * 62 / 100;      /* the cloud's bottom, leaving room for rain */
    switch ((fc_icon_t)kind) {
    case FC_SUN:  sun(ctx, cx, y + s / 2, s / 5); break;
    case FC_MOON: {
        lv_color_t bg = lv_obj_get_style_bg_color(lv_obj_get_parent(o), 0);
        if (lv_obj_get_style_bg_opa(lv_obj_get_parent(o), 0) < LV_OPA_50) bg = lv_color_black();
        circle(ctx, cx, y + s / 2, s / 4, lv_color_hex(0xfff3c4));
        circle(ctx, cx + s / 8, y + s / 2 - s / 10, s / 4, bg);       /* a crescent */
        break;
    }
    case FC_SUN_CLOUD:
        sun(ctx, x + s * 36 / 100, y + s * 34 / 100, s / 7);
        cloud(ctx, cx + s / 10, y + s * 78 / 100, s * 6 / 10, grey);
        break;
    case FC_FOG:
        for (int i = 0; i < 4; i++) line(ctx, x + s / 6 + (i % 2) * s / 10, y + s * (30 + i * 14) / 100,
                                         x + s * 5 / 6 - (i % 2) * s / 10, y + s * (30 + i * 14) / 100, s / 14, grey);
        break;
    case FC_CLOUD: cloud(ctx, cx, y + s * 72 / 100, s * 8 / 10, grey); break;
    default: {                                /* a cloud with something falling from it */
        bool storm = kind == FC_THUNDER;
        cloud(ctx, cx, base, s * 8 / 10, storm ? dark : grey);
        for (int i = 0; i < 3; i++) {
            lv_coord_t dx = cx - s / 4 + i * s / 4, top = base + s / 14;
            if (kind == FC_RAIN || (kind == FC_SLEET && i != 1))
                line(ctx, dx, top, dx - s / 14, top + s / 5, s / 18 + 1, blue);
            else if (kind == FC_DRIZZLE)
                line(ctx, dx, top, dx - s / 30, top + s / 12, s / 18 + 1, blue);
            else if (kind == FC_SNOW || kind == FC_SLEET)
                circle(ctx, dx - s / 30, top + s / 10, s / 18 + 1, lv_color_white());
        }
        if (storm) {
            lv_color_t y1 = lv_palette_main(LV_PALETTE_YELLOW);
            line(ctx, cx + s / 20, base, cx - s / 12, base + s / 6, s / 16 + 1, y1);
            line(ctx, cx - s / 12, base + s / 6, cx + s / 12, base + s / 6, s / 16 + 1, y1);
            line(ctx, cx + s / 12, base + s / 6, cx - s / 20, base + s / 3, s / 16 + 1, y1);
        }
    }
    }
}

static lv_obj_t *icon_create(lv_obj_t *parent, int x, int y, int size)
{
    lv_obj_t *o = plain(parent, x, y, size, size);
    lv_obj_set_user_data(o, (void *)(intptr_t)-1);
    lv_obj_add_event_cb(o, icon_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

static void icon_set(lv_obj_t *o, int kind)
{
    if ((int)(intptr_t)lv_obj_get_user_data(o) == kind) return;
    lv_obj_set_user_data(o, (void *)(intptr_t)kind);
    lv_obj_invalidate(o);
}

/* --- Hold the clock: the next clock after 1 s; Wi-Fi setup after 10 s -------------------- */
static void clock_hold_cb(lv_event_t *e)
{
    static int64_t press_us;
    static bool changed;                                     /* this press has changed the clock */
    static int shown = -1;                                   /* seconds left on the countdown */
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) {
        press_us = esp_timer_get_time();
        changed = false;
        shown = -1;
    } else if (c == LV_EVENT_PRESSING && press_us) {
        int64_t held_us = esp_timer_get_time() - press_us;
        if (!changed && held_us >= CHANGE_MS * 1000LL) {     /* once a press */
            changed = true;
            if (!clock_face_is_digital(face)) {              /* analogue -> digital */
                clock_face_digital(face, true);
                home_digital_save(1);
            } else {                                         /* digital -> the big clock */
                clock_face_digital(face, false);             /* (analogue when she comes back) */
                home_digital_save(0);
                press_us = 0;                                /* no Wi-Fi countdown under it */
                big_clock_show();
                return;
            }
        }
        int held = (int)(held_us / 1000000);
        if (held < HOLD_QUIET) return;
        int left = HOLD_S - held;
        if (left == shown) return;
        shown = left;
        if (left > 0) {
            lv_label_set_text_fmt(hold_l, "Keep holding\nWi-Fi setup\nin %d", left);
            lv_obj_clear_flag(hold_l, LV_OBJ_FLAG_HIDDEN);
        } else {
            press_us = 0;                                    /* once */
            lv_label_set_text(hold_l, "Starting\nWi-Fi setup...");
            ESP_LOGW(TAG, "Wi-Fi setup asked for: clock held for %d s", HOLD_S);
            wifi_setup_again();
        }
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        if (press_us) lv_obj_add_flag(hold_l, LV_OBJ_FLAG_HIDDEN);   /* let go: nothing happens */
        press_us = 0;
    }
}

/* --- The window ---------------------------------------------------------------------- */
void home_build(lv_obj_t *win)
{
    fc = heap_caps_calloc(1, sizeof(forecast_t), MALLOC_CAP_SPIRAM);
    face = clock_face_create(win, 22, 4, 208, CLOCK_SECONDS);
    clock_face_digital(face, home_digital);
    lv_obj_add_flag(face, LV_OBJ_FLAG_CLICKABLE);            /* a tap swaps it; a 10-second hold: Wi-Fi */
    lv_obj_add_event_cb(face, clock_hold_cb, LV_EVENT_ALL, NULL);
    hold_l = text_at(win, 22, 54, 208, FONT_28, lv_color_white());
    lv_obj_set_style_text_align(hold_l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(hold_l, lv_color_hex(0x37474f), 0);
    lv_obj_set_style_bg_opa(hold_l, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(hold_l, 14, 0);
    lv_obj_set_style_pad_ver(hold_l, 8, 0);
    lv_obj_add_flag(hold_l, LV_OBJ_FLAG_HIDDEN);
    ny_l = text_at(win, 0, 218, 252, FONT_BIG, C_SOFT);      /* Gary's time, under hers */
    lv_obj_set_style_text_align(ny_l, LV_TEXT_ALIGN_CENTER, 0);
    day_l   = text_at(win, 260, 4, WIN_W - 260, FONT_40, C_TEXT);     /* "Tuesday 15" */
    date_l  = text_at(win, 260, 52, WIN_W - 260, FONT_32, C_TEXT);    /* "December", in line with it */
    part_l  = text_at(win, 260, 94, WIN_W - 260, FONT_28, C_SOFT);
    now_icon = icon_create(win, 252, 130, 84);
    temp_l  = text_at(win, 342, 134, 120, FONT_HUGE, C_TEXT);
    words_l = text_at(win, 444, 132, WIN_W - 444, FONT_28, C_TEXT);
    feels_l = text_at(win, 260, 220, WIN_W - 260, FONT_BIG, C_SOFT);
    lv_label_set_text(words_l, "Waiting for the weather...");
    for (int i = 0; i < CARDS; i++) {
        lv_obj_t *c = plain(win, i * (CARD_W + 8), 262, CARD_W, 196);
        lv_obj_set_style_bg_color(c, C_CARD, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(c, 14, 0);
        card_name[i]  = text_at(c, 0, 6, CARD_W, FONT_28, C_TEXT);
        card_icon[i]  = icon_create(c, (CARD_W - 64) / 2, 40, 64);
        card_temp[i]  = text_at(c, 0, 106, CARD_W, FONT_28, C_TEXT);
        card_words[i] = text_at(c, 6, 140, CARD_W - 12, FONT_PANE, C_TEXT);
        card_more[i]  = text_at(c, 6, 166, CARD_W - 12, FONT_PANE, C_SOFT);
        lv_obj_t *ls[] = { card_name[i], card_temp[i], card_words[i], card_more[i] };
        for (int k = 0; k < 4; k++) lv_obj_set_style_text_align(ls[k], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(card_words[i], LV_LABEL_LONG_DOT);
    }
    old_l = text_at(win, 0, 462, WIN_W, &lv_font_montserrat_12, lv_palette_main(LV_PALETTE_AMBER));
}

static void forecast_show(void)
{
    char buf[64];
    if (!fc || !fc->have) return;
    snprintf(buf, sizeof(buf), "%d\xC2\xB0", fc->temp);                /* "11°" */
    set_text(temp_l, buf);
    set_text(words_l, fc_words(fc->code, fc->is_day));
    icon_set(now_icon, fc_icon(fc->code, fc->is_day));
    const char *wind = fc_wind_words(fc->wind_mph, fc->gust_mph);
    if (fc->feels <= fc->temp - 3 || fc->feels >= fc->temp + 3)
        snprintf(buf, sizeof(buf), "Feels like %d\xC2\xB0. %s", fc->feels, wind);
    else
        snprintf(buf, sizeof(buf), "%s", wind);
    set_text(feels_l, buf);

    /* The cards: today, tomorrow, the day after, by today's date (after
     * midnight an old answer's first day is yesterday: skip it). */
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    int first = 0;
    for (int i = 0; i < fc->n_days; i++) {
        const fc_day_t *d = &fc->day[i];
        if (d->year == lt.tm_year + 1900 && d->month == lt.tm_mon + 1 && d->mday == lt.tm_mday) { first = i; break; }
    }
    for (int k = 0; k < CARDS; k++) {
        int i = first + k;
        if (i >= fc->n_days) {
            set_text(card_name[k], ""); set_text(card_temp[k], ""); set_text(card_words[k], ""); set_text(card_more[k], "");
            icon_set(card_icon[k], -1);
            continue;
        }
        const fc_day_t *d = &fc->day[i];
        if (k == 0 && clock_set()) set_text(card_name[k], "Today");
        else if (k == 1 && clock_set()) set_text(card_name[k], "Tomorrow");
        else {
            struct tm dt = { .tm_year = d->year - 1900, .tm_mon = d->month - 1, .tm_mday = d->mday, .tm_hour = 12 };
            mktime(&dt);                                              /* fills in the weekday */
            set_text(card_name[k], DAYS[dt.tm_wday]);
        }
        icon_set(card_icon[k], fc_icon(d->code, true));
        snprintf(buf, sizeof(buf), "%d\xC2\xB0 / %d\xC2\xB0", d->t_max, d->t_min);
        set_text(card_temp[k], buf);
        set_text(card_words[k], fc_words(d->code, true));
        const char *more = d->rain_pct >= 50 && fc_icon(d->code, true) < FC_DRIZZLE ? fc_rain_words(d->rain_pct)
                         : d->wind_mph >= 16 ? fc_wind_words(d->wind_mph, -1) : "";
        set_text(card_more[k], more);
    }
    /* Old news says so: an amber line at the bottom with the time it's from
     * (nothing there otherwise). */
    if (fc->fetched && now - fc->fetched > 3 * 3600) {
        struct tm ft;
        localtime_r(&fc->fetched, &ft);
        char t[16];
        fmt_time(t, sizeof(t), &ft);
        snprintf(buf, sizeof(buf), "Weather from %s %s (no newer yet)", DAYS[ft.tm_wday], t);
        set_text(old_l, buf);
    } else {
        set_text(old_l, "");
    }
}

void home_timer_cb(lv_timer_t *t)
{
    static time_t shown;
    static uint32_t seen;
    static int last_mday = -1, last_min = -1;
    time_t now = time(NULL);
    if (now == shown) return;
    shown = now;
    if (!night_now && !big_clock) clock_face_tick(face);         /* not while a big clock covers it */
    if (!clock_set()) {
        set_text(day_l, "");
        set_text(date_l, "");
        set_text(part_l, "Setting the clock...");
        set_text(ny_l, "");
    } else {
        struct tm lt;
        localtime_r(&now, &lt);
        char buf[48], tm[16];
        snprintf(buf, sizeof(buf), "%s %d", DAYS[lt.tm_wday], lt.tm_mday);
        set_text(day_l, buf);
        set_text(date_l, MONTHS[lt.tm_mon]);
        fmt_time(tm, sizeof(tm), &lt);
        snprintf(buf, sizeof(buf), "%s, %s", part_of_day(lt.tm_hour), tm);
        set_text(part_l, buf);
        struct tm ny;
        new_york(now, &ny);
        fmt_time(tm, sizeof(tm), &ny);
        snprintf(buf, sizeof(buf), "New York %s", tm);
        set_text(ny_l, buf);
        if (lt.tm_mday != last_mday || (lt.tm_min % 10 == 0 && lt.tm_min != last_min)) {   /* a new day; old news */
            last_mday = lt.tm_mday;
            seen--;                                                   /* redo the cards */
        }
        last_min = lt.tm_min;
    }
    if (fc && forecast_version() != seen) {
        seen = forecast_version();
        forecast_get(fc);
        forecast_show();
    }
}
