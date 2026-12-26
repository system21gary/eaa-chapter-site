/*
 * Mom's Radar · settings: what's saved in NVS, brightness (the backlight is
 * on/off, so a dark sheet dims it), the clock (always UK time), the night
 * clock, and the values the settings page (webconfig.c) reads and writes.
 * From Plane Radar 1.0's ui_settings.c, made smaller.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui.h"

static const char *TAG = "moms";

/* --- Brightness, done in software (1.0, ticket 03) ---------------------------------
 * The backlight can't dim, so a see-through black sheet lies over the whole
 * picture on LVGL's top layer. It isn't clickable: touches pass through.    */
lv_obj_t *dim_sheet;
uint8_t brightness = 100;                  /* 20..100 %, "bright"               */
uint8_t clock_12h = 1;                     /* "h12": 12-hour, as she's used to   */
uint8_t range_idx = 1;                     /* "rng": 25 nm                       */
uint8_t sweep_on = 1;                      /* "sweep"                            */
uint8_t night_from = 22, night_to = 7, night_pct = 30;   /* "nfr", "nto", "npc" */
uint32_t boot_count;

static void set_sheet(uint8_t pct)
{
    lv_obj_set_style_bg_opa(dim_sheet, (lv_opa_t)((100 - pct) * 255 / 100), 0);
}

void apply_brightness(uint8_t pct)
{
    brightness = pct;
    set_sheet(pct);
}

lv_obj_t *full_screen_layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    return o;
}

/* --- Remembering settings: NVS (namespace "gift"; the Wi-Fi stays in "radar") --- */
#define NVS_NS "gift"

void settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());   /* partition full or old format: start fresh */
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    nvs_handle_t h;
    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &h));
    nvs_get_u8(h, "bright", &brightness);
    nvs_get_u8(h, "h12", &clock_12h);
    nvs_get_u8(h, "rng", &range_idx);
    nvs_get_u8(h, "sweep", &sweep_on);
    nvs_get_u8(h, "nfr", &night_from);
    nvs_get_u8(h, "nto", &night_to);
    nvs_get_u8(h, "npc", &night_pct);
    if (brightness < 20 || brightness > 100) brightness = 100;           /* never trust flash */
    if (range_idx >= RANGE_COUNT) range_idx = 1;
    if (night_from > 23 || night_to > 23) { night_from = 22; night_to = 7; }
    if (night_pct < 20 || night_pct > 100) night_pct = 30;
    nvs_get_u32(h, "boots", &boot_count);
    boot_count++;
    nvs_set_u32(h, "boots", boot_count);
    ESP_ERROR_CHECK(nvs_commit(h));
    nvs_close(h);
    ESP_LOGI(TAG, "Start #%" PRIu32 ", brightness %u%%", boot_count, brightness);
}

static void settings_save_u8(const char *key, uint8_t value)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, key, value);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved %s = %u (%s)", key, value, esp_err_to_name(err));
}

void range_next(void)                          /* the Zoom button on the radar */
{
    range_idx = (range_idx + 1) % RANGE_COUNT;
    show_range();
    settings_save_u8("rng", range_idx);
}

/* --- The clock -----------------------------------------------------------------------
 * Always UK time, summer time by itself (main.c sets TZ). SNTP sets the
 * clock from the internet; until then there are no hands on the clocks.   */
void time_synced_cb(struct timeval *tv)
{
    struct tm ut;
    gmtime_r(&tv->tv_sec, &ut);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%SZ", &ut);
    ESP_LOGI(TAG, "Network time set: %s", buf);
}

bool clock_set(void) { return time(NULL) > 1700000000; }

void fmt_time(char *out, size_t len, const struct tm *t)
{
    if (clock_12h) {
        int h = t->tm_hour % 12;
        snprintf(out, len, "%d:%02d %s", h ? h : 12, t->tm_min, t->tm_hour < 12 ? "am" : "pm");
    } else {
        snprintf(out, len, "%02d:%02d", t->tm_hour, t->tm_min);
    }
}

/* --- The night clock -----------------------------------------------------------------
 * From 22:00 to 07:00 (the settings page can change it) a big clock covers
 * the screen, dimmed: never dark, so it never looks broken. A tap anywhere
 * shows the windows again, at full brightness, until 5 minutes after the
 * last touch.
 *
 * The big clock: the same picture by day, at the usual brightness, chosen
 * from the Weather clock (ui_home.c, a half-second hold). A half-second
 * hold anywhere on it goes back to Weather; a quick tap does nothing.
 *
 * The sun and moon, top right: the moon starts night early (dimmed, and a
 * tap shows the windows, as at night); the sun ends it early and the clock
 * stays, bright. Either lasts only until the next timed switch (22:00 or
 * 07:00 as set): then the timetable is in charge again.                    */
#define NIGHT_WAKE_MS (5 * 60 * 1000)
#define NIGHT_TEST    0                    /* 1: night on odd minutes, to try it by day */
#define BIG_EXIT_MS   500                  /* hold the big clock this long: back to Weather */
bool night_now;
bool big_clock;                            /* the big clock by day (it covers the screen) */
static bool covered;                       /* the clock layer shows (night, or big_clock) */
static time_t night_shown;                 /* clock_timer_cb: the second last handled */
static lv_obj_t *night_layer, *night_face, *night_day, *night_date, *night_year, *night_part, *night_ny;
static bool night_woken;                   /* tapped: the windows show for a while */
static bool night_recheck;
static lv_obj_t *night_icon;               /* top right: the moon by day, the sun at night */
static int8_t by_hand = -1;                /* -1: the timetable; 0: day; 1: night (the icon) */
static bool by_hand_sched;                 /* the timetable's night or day when she chose */

static bool is_night(const struct tm *t)
{
#if NIGHT_TEST
    return t->tm_min % 2 == 1;
#endif
    if (night_from == night_to) return false;
    if (night_from < night_to) return t->tm_hour >= night_from && t->tm_hour < night_to;
    return t->tm_hour >= night_from || t->tm_hour < night_to;
}

/* The windows again: from the night clock (a tap), or the big clock (a
 * hold, or "Yes, show me"). */
void night_wake(void)
{
    bool was_big = big_clock;
    big_clock = false;
    if (!night_now && !was_big) return;
    if (night_now) night_woken = true;
    lv_obj_add_flag(night_layer, LV_OBJ_FLAG_HIDDEN);
    set_sheet(brightness);
    night_now = false;
    covered = false;
    ESP_LOGI(TAG, "%s", was_big ? "Big clock: back to Weather" : "Night: woken by a tap");
}

void big_clock_show(void)
{
    big_clock = true;
    night_shown = 0;                                   /* now, not at the next second */
    clock_timer_cb(NULL);
}

/* The icon, drawn: a sun with eight rays, or a crescent moon (a black disc
 * over a pale one: the layer behind is black). */
#define ICON_SIZE 64
static void icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_opa = LV_OPA_COVER;
    if (night_now) {                                    /* the sun: press it for day */
        lv_color_t sun = lv_color_hex(0xffc83d);
        lv_draw_line_dsc_t l;
        lv_draw_line_dsc_init(&l);
        l.color = sun;
        l.width = 4;
        l.round_start = l.round_end = 1;
        static const int8_t dir[8][2] = { {10,0}, {7,7}, {0,10}, {-7,7}, {-10,0}, {-7,-7}, {0,-10}, {7,-7} };
        for (int i = 0; i < 8; i++) {                  /* rays from 20 to 29 px out */
            lv_point_t p1 = { (lv_coord_t)(cx + dir[i][0] * 20 / 10), (lv_coord_t)(cy + dir[i][1] * 20 / 10) };
            lv_point_t p2 = { (lv_coord_t)(cx + dir[i][0] * 29 / 10), (lv_coord_t)(cy + dir[i][1] * 29 / 10) };
            lv_draw_line(ctx, &l, &p1, &p2);
        }
        d.bg_color = sun;
        lv_area_t c = { cx - 14, cy - 14, cx + 14, cy + 14 };
        lv_draw_rect(ctx, &d, &c);
    } else {                                            /* the moon: press it for night */
        d.bg_color = lv_color_hex(0xe0e6ea);
        lv_area_t c = { cx - 24, cy - 24, cx + 24, cy + 24 };
        lv_draw_rect(ctx, &d, &c);
        d.bg_color = lv_color_black();
        lv_area_t b = { cx - 12, cy - 32, cx + 36, cy + 16 };
        lv_draw_rect(ctx, &d, &b);
    }
}

static void icon_tap_cb(lv_event_t *e)
{
    (void)e;
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    bool sched = is_night(&lt);
    bool want_night = !night_now;                       /* the moon: night; the sun: day */
    by_hand = want_night == sched ? -1 : want_night;
    by_hand_sched = sched;
    if (want_night) night_woken = false;
    else big_clock = true;                              /* day early: the clock stays, bright */
    night_recheck = true;
    night_shown = 0;                                    /* now, not at the next second */
    ESP_LOGI(TAG, "%s pressed at %02d:%02d", want_night ? "Moon" : "Sun", lt.tm_hour, lt.tm_min);
    clock_timer_cb(NULL);
}

static void night_tap_cb(lv_event_t *e)
{
    static int64_t press_us;
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_CLICKED) {                       /* a tap: wakes the night clock only */
        if (night_now) night_wake();
    } else if (c == LV_EVENT_PRESSED) {
        press_us = esp_timer_get_time();
    } else if (c == LV_EVENT_PRESSING && press_us && esp_timer_get_time() - press_us >= BIG_EXIT_MS * 1000LL) {
        press_us = 0;                                  /* a half-second hold: back to Weather */
        night_wake();
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        press_us = 0;
    }
}

void night_build(void)
{
    night_layer = full_screen_layer(lv_layer_top());
    lv_obj_set_style_bg_opa(night_layer, LV_OPA_COVER, 0);
    lv_obj_add_flag(night_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(night_layer, night_tap_cb, LV_EVENT_ALL, NULL);
    night_face = clock_face_create(night_layer, 24, 24, 432, CLOCK_DARK);
    night_day  = text_at(night_layer, 480, 110, 310, FONT_HUGE, lv_color_white());   /* "Wednesday" */
    night_date = text_at(night_layer, 480, 180, 310, FONT_40, lv_color_white());     /* "16 December" */
    night_year = text_at(night_layer, 480, 230, 310, FONT_40, lv_color_white());     /* "2026" */
    night_part = text_at(night_layer, 480, 300, 310, FONT_40, C_SOFT);              /* "Afternoon" */
    night_ny   = text_at(night_layer, 480, 370, 310, FONT_40, C_SOFT);              /* "New York" over "6:25 am" */
    lv_obj_set_style_text_line_space(night_ny, 6, 0);   /* the same 50 px steps as the date and year */
    night_icon = lv_obj_create(night_layer);
    lv_obj_remove_style_all(night_icon);
    lv_obj_set_size(night_icon, ICON_SIZE, ICON_SIZE);
    lv_obj_set_pos(night_icon, 800 - 24 - ICON_SIZE, 20);
    lv_obj_set_ext_click_area(night_icon, 20);         /* an easy target for a finger */
    lv_obj_add_flag(night_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(night_icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(night_icon, icon_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(night_icon, icon_tap_cb, LV_EVENT_CLICKED, NULL);
}

const char *const MONTHS[12] = { "January", "February", "March", "April", "May", "June", "July",
                                 "August", "September", "October", "November", "December" };
const char *const DAYS[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };

/* "Morning", "Afternoon", "Evening" or "Night": the time of day in words. */
/* New York's time without touching TZ (other tasks share it): EST, or EDT
 * from the second Sunday in March to the first Sunday in November, 2 am. */
void new_york(time_t utc, struct tm *out)
{
    struct tm u;
    gmtime_r(&utc, &u);
    int y = u.tm_year;
    struct tm m = { .tm_year = y, .tm_mon = 2, .tm_mday = 1, .tm_hour = 12 };
    struct tm n = { .tm_year = y, .tm_mon = 10, .tm_mday = 1, .tm_hour = 12 };
    mktime(&m);                                               /* only for the weekday of the 1st */
    mktime(&n);
    int mar_sun2 = 1 + (7 - m.tm_wday) % 7 + 7;               /* second Sunday in March */
    int nov_sun1 = 1 + (7 - n.tm_wday) % 7;                   /* first Sunday in November */
    bool dst = (u.tm_mon > 2 && u.tm_mon < 10)
            || (u.tm_mon == 2 && (u.tm_mday > mar_sun2 || (u.tm_mday == mar_sun2 && u.tm_hour >= 7)))
            || (u.tm_mon == 10 && (u.tm_mday < nov_sun1 || (u.tm_mday == nov_sun1 && u.tm_hour < 6)));
    time_t local = utc - (dst ? 4 : 5) * 3600;
    gmtime_r(&local, out);
}

const char *part_of_day(int hour)
{
    if (hour >= 5 && hour < 12) return "Morning";
    if (hour >= 12 && hour < 17) return "Afternoon";
    if (hour >= 17 && hour < 21) return "Evening";
    return "Night";
}

void clock_timer_cb(lv_timer_t *t)
{
    time_t now = time(NULL);
    if (now == night_shown) return;
    night_shown = now;
    if (!clock_set()) return;
    struct tm lt;
    localtime_r(&now, &lt);
    bool sched = is_night(&lt);
    if (by_hand >= 0 && sched != by_hand_sched) {          /* a timed switch: the timetable wins */
        by_hand = -1;
        ESP_LOGI(TAG, "Timed switch at %02d:%02d: sun/moon choice ended", lt.tm_hour, lt.tm_min);
    }
    bool night = by_hand >= 0 ? by_hand : sched;
    if (!night) night_woken = false;                       /* morning: the next night starts afresh */
    if (night && night_woken && lv_disp_get_inactive_time(NULL) > NIGHT_WAKE_MS) night_woken = false;
    bool show = night && !night_woken;                     /* the night clock, dimmed */
    bool cover = show || big_clock;                        /* ... or the big clock, by day */
    if (show != night_now || cover != covered || night_recheck) {
        night_now = show;
        covered = cover;
        night_recheck = false;
        if (cover) lv_obj_clear_flag(night_layer, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(night_layer, LV_OBJ_FLAG_HIDDEN);
        set_sheet(show && night_pct < brightness ? night_pct : brightness);   /* dimmed only at night */
        sweep_update_running();                            /* nobody sees the radar under it */
        lv_obj_invalidate(night_icon);                     /* the sun at night, the moon by day */
        ESP_LOGI(TAG, "%s %s at %02d:%02d", show || !cover ? "Night clock" : "Big clock",
                 cover ? "on" : "off", lt.tm_hour, lt.tm_min);
    }
    if (covered) {
        char buf[32];
        strftime(buf, sizeof(buf), "%A", &lt);
        set_text(night_day, buf);
        snprintf(buf, sizeof(buf), "%d %s", lt.tm_mday, MONTHS[lt.tm_mon]);
        set_text(night_date, buf);
        snprintf(buf, sizeof(buf), "%d", lt.tm_year + 1900);
        set_text(night_year, buf);
        set_text(night_part, part_of_day(lt.tm_hour));
        struct tm ny;                                       /* Gary's time, at the bottom */
        char tm[16];
        new_york(now, &ny);
        fmt_time(tm, sizeof(tm), &ny);
        snprintf(buf, sizeof(buf), "New York\n%s", tm);
        set_text(night_ny, buf);
        clock_face_tick(night_face);
    }
}

/* --- The settings page (1.0, ticket 19) --------------------------------------------
 * webconfig.c runs in the web server's task, so it must not touch the screen.
 * It reads the settings and hands back new ones; we keep a copy and post
 * MSG_CONFIG, and the LVGL task applies them.                              */
static moms_config_t cfg_pending;
static portMUX_TYPE cfg_lock = portMUX_INITIALIZER_UNLOCKED;

void config_get(moms_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->range_nm = RANGES_NM[range_idx < RANGE_COUNT ? range_idx : 1];
    c->brightness = brightness;
    c->night_from = night_from;  c->night_to = night_to;  c->night_pct = night_pct;
    c->h12 = clock_12h;
    c->sweep = sweep_on;
    strlcpy(c->wifi, wifi_ssid, sizeof(c->wifi));
}

void config_set(const moms_config_t *c)
{
    portENTER_CRITICAL(&cfg_lock);
    cfg_pending = *c;
    portEXIT_CRITICAL(&cfg_lock);
    ui_msg_t m = { .kind = MSG_CONFIG };
    xQueueSend(ui_queue, &m, pdMS_TO_TICKS(100));
}

void config_apply(void)
{
    moms_config_t c;
    portENTER_CRITICAL(&cfg_lock);
    c = cfg_pending;
    portEXIT_CRITICAL(&cfg_lock);
    for (uint8_t i = 0; i < RANGE_COUNT; i++) {
        if (RANGES_NM[i] == c.range_nm && i != range_idx) {
            range_idx = i;
            show_range();
            settings_save_u8("rng", range_idx);
        }
    }
    if (c.brightness != brightness && c.brightness >= 20 && c.brightness <= 100) {
        brightness = c.brightness;
        settings_save_u8("bright", brightness);
        night_recheck = true;                               /* the sheet is set below, day or night */
    }
    if (c.night_from != night_from || c.night_to != night_to || c.night_pct != night_pct) {
        night_from = c.night_from;  night_to = c.night_to;  night_pct = c.night_pct;
        settings_save_u8("nfr", night_from);
        settings_save_u8("nto", night_to);
        settings_save_u8("npc", night_pct);
        night_recheck = true;
    }
    if (c.h12 != clock_12h) {
        clock_12h = c.h12;
        settings_save_u8("h12", clock_12h);
    }
    if (c.sweep != sweep_on) {
        sweep_on = c.sweep;
        sweep_update_running();
        settings_save_u8("sweep", sweep_on);
    }
    ESP_LOGI(TAG, "Settings page: applied");
}
