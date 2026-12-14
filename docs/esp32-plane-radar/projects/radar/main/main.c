/*
 * ESP32 Plane Radar · Ticket 25 (the airport's own weather station), stage 3:
 * on the mirror too. Stage 2: 5B2's AWOS every minute, read from its METAR
 * text (metar.c, awos.c), on the Wx tab, the arrow and the runways. The TAF
 * still from a neighbour.
 * Builds on tickets 03 (name, Screen off, brightness in NVS), 04 (Wi-Fi,
 * uptime task, UI queue, reconnecting), 05 (network-time clock) and 06 (memory
 * report, Debug panel, crash reports), 07 (layout, traffic module, list),
 * 08 (radar canvas and sweep), 09 (geo maths, aircraft on the radar),
 * 10 (airport picker), 12 (live ADS-B from adsb.fi), 13 (smooth motion),
 * 14 (routes from hexdb.io), 15 (the Movements board), 17 (gliders, OGN) and
 * 18 (any airport, remembered), 19 (setup from a phone, settings page) and
 * 20 (watchdogs, night, updates over Wi-Fi), 21 (the web mirror: a halo,
 * the airline, a full page per aircraft), 23 (the weather: METAR, TAF,
 * the wind on each runway, the arrow) and 24 (the runway in use, from the
 * traffic; on the mirror too).
 * Starts from Waveshare's 4.3B LVGL v8 demo (tag skeleton-v0). Only main.c
 * changes; Waveshare's display code in ../components is untouched.
 * Original demo: SPDX-FileCopyrightText 2023-2024 Espressif Systems, CC0-1.0.
 */
#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/i2c.h"
#include "esp_core_dump.h"
#include "esp_task_wdt.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_lv_adapter.h"
#include "lvgl.h"
#include "adsb.h"                    /* our own module: live traffic from adsb.fi */
#include "airports.h"                /* our own module: airports to centre on */
#include "geo.h"                     /* our own module: positions, distances */
#include "health.h"                  /* our own module: watchdogs, why it restarted */
#include "mirror.h"                  /* our own module: the radar for any screen */
#include "mirror_json.h"             /* ... and its data */
#include "routes.h"                  /* our own module: routes from hexdb.io */
#include "ogn.h"                      /* our own module: gliders (OGN) */
#include "portal.h"                   /* our own module: Wi-Fi setup from a phone */
#include "webconfig.h"                /* our own module: the settings page */
#include "mdns.h"                     /* espressif/mdns: a name instead of an IP address */
#include "traffic.h"                 /* our own module: the aircraft table */
#include "weather.h"                 /* our own module: METAR and TAF (ticket 23) */
#include "waveshare_rgb_lcd_port.h"

#if !LV_FONT_MONTSERRAT_48
#error "Font Montserrat 48 is off. Add CONFIG_LV_FONT_MONTSERRAT_48=y to sdkconfig.defaults, delete the sdkconfig file, then build again (Lesson 03, step 1)."
#endif

static const char *TAG = "radar";

/* --- Backlight -------------------------------------------------------------
 * On this board the backlight is a plain on/off switch: pin EXIO2 of the CH422G
 * IO-expander chip, reached over I2C (address 0x38 sets its output pins).
 * 0x1E = EXIO1..EXIO4 high (backlight on). 0x1A = the same with EXIO2 low (off).
 * Values match Waveshare's waveshare_rgb_lcd_backlight_on().                  */
#define CH422G_OUTPUT_ADDR  0x38
#define CH422G_BL_ON        0x1E
#define CH422G_BL_OFF       0x1A

static void backlight_set(bool on)
{
    uint8_t v = on ? CH422G_BL_ON : CH422G_BL_OFF;
    esp_err_t err = i2c_master_write_to_device(I2C_MASTER_NUM, CH422G_OUTPUT_ADDR, &v, 1,
                                               pdMS_TO_TICKS(I2C_MASTER_TIMEOUT_MS));
    ESP_LOGI(TAG, "Backlight %s (%s)", on ? "on" : "off", esp_err_to_name(err));
}

/* --- Brightness, done in software -------------------------------------------
 * The light cannot dim, so we lay a see-through black sheet over the whole
 * picture on LVGL's "top layer". It is not clickable, so touches pass through. */
static lv_obj_t *dim_sheet;     /* the black sheet                       */
static lv_obj_t *pct_label;     /* shows "70%"                           */
static lv_obj_t *wake_catcher;  /* full-screen tap target while screen off */
static uint8_t brightness = 100; /* 20..100 percent                       */
static uint8_t zone_idx;         /* which time zone, saved as "tz"       */
static uint8_t clock_12h;        /* 1 = 12-hour clock, saved as "h12"    */
static uint8_t range_idx = 3;    /* index into RANGES_NM (25 nm), saved as "rng" */
static uint8_t sweep_on = 1;     /* 1 = sweep turning, saved as "sweep"   */
static uint8_t source = ADSB_SOURCE_BOTH;   /* ticket 17: saved as "src"     */
static uint8_t ogn_unnamed = 1;  /* ticket 19: show gliders we can't name, "ogu" */
static uint8_t night_from = 23, night_to = 6, night_pct = 20;   /* ticket 19: see Night mode */
static uint8_t night_off;        /* ticket 20: 1 = screen off at night instead of dim, "nof" */

/* How dark the sheet is. Separate from 'brightness' so night mode can dim
 * the screen without forgetting your daytime setting.                       */
static void set_sheet(uint8_t pct)
{
    lv_obj_set_style_bg_opa(dim_sheet, (lv_opa_t)((100 - pct) * 255 / 100), 0);
}

static void apply_brightness(uint8_t pct)     /* your choice, from the slider */
{
    brightness = pct;
    set_sheet(pct);
    lv_label_set_text_fmt(pct_label, "%u%%", pct);
}

/* --- Remembering settings: NVS ---------------------------------------------
 * NVS (non-volatile storage) is a small key/value store in flash, in the "nvs"
 * partition you saw in the boot log. Values survive power cuts and reflashing.
 * Namespace "radar" holds our keys: "bright" (u8) and "boots" (u32).          */
#define NVS_NS "radar"
static uint32_t boot_count;

/* Ticket 18: airports are saved by their code ("EGBB"), never by their place
 * in the table: a new table (tools/make_airports.py) may move them.      */
static char saved_centre[8], saved_recent[24];       /* read at boot */
static char saved_watched[8];                        /* the Movements airport, "wch" */
static uint8_t linked = 1;                           /* 1: Movements follows the centre, "lnk" */
static const airport_t *watched;                     /* the airport Movements watches */
static void watched_set(const airport_t *a);         /* below, with the picker */

/* Ticket 19: "HOME", a place of your own to centre on, set on the settings
 * page (NVS "hla", "hlo": millionths of a degree). Near home is plenty: a
 * ZIP code's middle, never a street address in shared code.              */
static airport_t home_place = { .code = "HOME", .icao = "", .iata = "", .name = "Home", .rank = 2 };
static bool home_set;

/* airport_find(), plus HOME when it's set. Used wherever a code is typed or saved. */
static const airport_t *find_place(const char *code)
{
    if (strcasecmp(code, "HOME") == 0) return home_set ? &home_place : NULL;
    return airport_find(code);
}

static void settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());   /* partition full or old format: start fresh */
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    nvs_handle_t h;
    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &h));
    uint8_t b = 100;
    if (nvs_get_u8(h, "bright", &b) == ESP_OK && b >= 20 && b <= 100) {
        brightness = b;                          /* key missing on first boot: keep 100 */
    }
    nvs_get_u8(h, "tz", &zone_idx);             /* missing on first boot: stays 0 (UK) */
    nvs_get_u8(h, "h12", &clock_12h);           /* missing on first boot: 24-hour      */
    if (nvs_get_u8(h, "rng", &range_idx) != ESP_OK) {    /* ticket 17: new list of ranges */
        uint8_t old;                                     /* saved before it? translate once */
        static const uint8_t OLD_TO_NEW[] = { 1, 3, 4, 5 };   /* 10, 25, 50, 100 nm */
        if (nvs_get_u8(h, "range", &old) == ESP_OK && old < 4) range_idx = OLD_TO_NEW[old];
        nvs_set_u8(h, "rng", range_idx);
    }
    nvs_get_u8(h, "sweep", &sweep_on);          /* missing on first boot: sweep on     */
    nvs_get_u8(h, "src", &source);              /* missing on first boot: Both         */
    size_t len = sizeof(saved_centre);              /* ticket 18: missing on first boot: "" */
    nvs_get_str(h, "ctr", saved_centre, &len);
    len = sizeof(saved_recent);
    nvs_get_str(h, "rec", saved_recent, &len);
    len = sizeof(saved_watched);
    nvs_get_str(h, "wch", saved_watched, &len);
    nvs_get_u8(h, "lnk", &linked);
    nvs_get_u8(h, "nfr", &night_from);          /* ticket 19: the settings page */
    nvs_get_u8(h, "nto", &night_to);
    nvs_get_u8(h, "npc", &night_pct);
    nvs_get_u8(h, "nof", &night_off);           /* ticket 20: missing: dim, as before */
    nvs_get_u8(h, "ogu", &ogn_unnamed);
    int32_t hla, hlo;
    if (nvs_get_i32(h, "hla", &hla) == ESP_OK && nvs_get_i32(h, "hlo", &hlo) == ESP_OK) {
        home_place.lat = hla / 1e6f;
        home_place.lon = hlo / 1e6f;
        home_set = true;
    }
    if (night_from > 23 || night_to > 23) { night_from = 23; night_to = 6; }   /* never trust flash */
    if (night_pct < 20 || night_pct > 100) night_pct = 20;
    nvs_get_u32(h, "boots", &boot_count);       /* missing on first boot: stays 0 */
    boot_count++;
    nvs_set_u32(h, "boots", boot_count);
    ESP_ERROR_CHECK(nvs_commit(h));             /* nothing is saved until commit */
    nvs_close(h);
    ESP_LOGI(TAG, "Boot #%" PRIu32 ", saved brightness %u%%", boot_count, brightness);
}

/* Save one small setting. Same open / set / commit / close as brightness. */
static void settings_save_str(const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, key, value);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved %s = %s (%s)", key, value, esp_err_to_name(err));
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

static void settings_save_brightness(uint8_t pct)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "bright", pct);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved brightness %u%% (%s)", pct, esp_err_to_name(err));
}

/* Save once, when the finger lifts, not on every tiny slider movement:
 * flash wears out after many writes, so we write only what we need.  */
static void slider_released_cb(lv_event_t *e)
{
    settings_save_brightness(brightness);
}

static void slider_changed_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    apply_brightness((uint8_t)lv_slider_get_value(slider));
}

static void sweep_update_running(void);          /* defined further down (declaration) */
static bool screen_dark;

static void wake_cb(lv_event_t *e)
{
    screen_dark = false;
    sweep_update_running();
    lv_obj_add_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);
    backlight_set(true);
}

static void screen_off_cb(lv_event_t *e)
{
    screen_dark = true;                                  /* backlight off: stop the sweep */
    sweep_update_running();
    backlight_set(false);
    lv_obj_clear_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);   /* next tap anywhere wakes it */
}

/* A plain full-screen object with no border, padding or rounded corners. */
static lv_obj_t *full_screen_layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    return o;
}

/* --- The clock ---------------------------------------------------------------
 * The chip keeps time once it is set, but starts every power-up at 1970.
 * SNTP fills in the real time from the internet. The TZ string tells the C
 * library our time zone AND its summer-time rules, so BST/GMT switches by itself:
 *   "GMT0BST,M3.5.0/1,M10.5.0" = GMT, or BST from the last Sunday in March 01:00
 *   to the last Sunday in October. Zulu (UTC) needs no rules at all.          */
#define TZ_UK "GMT0BST,M3.5.0/1,M10.5.0"

/* The two places this clock lives. New York's rule: EST, or EDT from the second
 * Sunday in March to the first Sunday in November (02:00 is the default). */
typedef struct { const char *label; const char *tz; } zone_t;
static const zone_t ZONES[] = {
    { "UK",      TZ_UK },
    { "US East", "EST5EDT,M3.2.0,M11.1.0" },
};
#define ZONE_COUNT (sizeof(ZONES) / sizeof(ZONES[0]))
static lv_obj_t *zone_btn_label;

static lv_obj_t *local_label, *zulu_label, *date_label;

/* --- Night mode ----------------------------------------------------------------
 * From 23:00 to 06:00 local time the screen dims to 20% by itself, then goes
 * back to your brightness. Move the slider at night and your choice wins until
 * morning. Set NIGHT_TEST to 1 to test without staying up: night on odd minutes.
 * Ticket 19: the hours and how dim are settings now (the settings page),
 * saved as "nfr", "nto" and "npc". From = until means no night mode.      */
#define NIGHT_TEST        0

static bool night_mode;
static bool night_recheck;      /* ticket 19: the hours changed, decide again */
static bool night_darkened;     /* ticket 20: night mode switched the screen off */
#define NIGHT_REDARK_MS (5 * 60 * 1000)   /* woken at night: dark again after 5 min untouched */

static bool is_night(int hour)
{
    if (night_from == night_to) return false;                       /* switched off */
    if (night_from < night_to) return hour >= night_from && hour < night_to;   /* e.g. 01-05 */
    return hour >= night_from || hour < night_to;                   /* across midnight, 23-06 */
}
static lv_obj_t *night_label;
static time_t clock_shown;      /* the second currently on screen */

/* Switch time zone: tell the C library, then force the clock to redraw. */
static void apply_zone(uint8_t idx)
{
    zone_idx = idx < ZONE_COUNT ? idx : 0;
    setenv("TZ", ZONES[zone_idx].tz, 1);
    tzset();
    clock_shown = 0;
    if (zone_btn_label) lv_label_set_text(zone_btn_label, ZONES[zone_idx].label);
    ESP_LOGI(TAG, "Time zone: %s (%s)", ZONES[zone_idx].label, ZONES[zone_idx].tz);
}

static void zone_btn_cb(lv_event_t *e)          /* tap: next zone, remember it */
{
    apply_zone((zone_idx + 1) % ZONE_COUNT);
    settings_save_u8("tz", zone_idx);
}

static void local_time_tapped_cb(lv_event_t *e)  /* tap the time: 12 <-> 24 hours */
{
    clock_12h = !clock_12h;
    clock_shown = 0;
    settings_save_u8("h12", clock_12h);
}

/* Called by SNTP (in the network task) each time the clock is set. Log only. */
static void time_synced_cb(struct timeval *tv)
{
    struct tm ut;
    gmtime_r(&tv->tv_sec, &ut);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%SZ", &ut);
    ESP_LOGI(TAG, "Network time set: %s", buf);
}

/* LVGL timer, 4 times a second, inside the LVGL task. Redraws once per second. */
static void clock_timer_cb(lv_timer_t *t)
{
    time_t now = time(NULL);
    if (now == clock_shown) return;
    clock_shown = now;

    if (now < 1700000000) {                 /* before Nov 2023: not set yet */
        lv_label_set_text(local_label, "--:--:--");
        lv_label_set_text(zulu_label, "--:--Z");
        lv_label_set_text(date_label, "Waiting for network time...");
        return;
    }
    struct tm lt, ut;
    localtime_r(&now, &lt);
    gmtime_r(&now, &ut);
    char buf[40];
    strftime(buf, sizeof(buf), clock_12h ? "%I:%M %p" : "%H:%M:%S", &lt);  /* fits the status pane */
    lv_label_set_text(local_label, buf);               /* Zulu stays 24-hour, as pilots use it */
    strftime(buf, sizeof(buf), "%H:%MZ", &ut);
    lv_label_set_text(zulu_label, buf);
    strftime(buf, sizeof(buf), "%a %d %b %Y   %Z", &lt);  /* e.g. Sat 28 Nov 2026   GMT */
    lv_label_set_text(date_label, buf);

#if NIGHT_TEST
    bool night = lt.tm_min % 2 == 1;                    /* test: night on odd minutes */
#else
    bool night = is_night(lt.tm_hour);
#endif
    if (night != night_mode || night_recheck) {         /* only act when it changes */
        night_mode = night;
        night_recheck = false;
        bool dim = night && !night_off;                 /* ticket 20: dim, or ... */
        set_sheet(dim && brightness > night_pct ? night_pct : brightness);
        if (night && night_off && !screen_dark) {       /* ... screen off (a club at night) */
            screen_off_cb(NULL);
            night_darkened = true;
        }
        if ((!night || !night_off) && night_darkened) { /* morning (or back to dimming): wake */
            if (screen_dark) wake_cb(NULL);
            night_darkened = false;
        }
        if (night) lv_obj_clear_flag(night_label, LV_OBJ_FLAG_HIDDEN);
        else       lv_obj_add_flag(night_label, LV_OBJ_FLAG_HIDDEN);
        ESP_LOGI(TAG, "Night mode %s at %02d:%02d (%s)", night ? "on" : "off", lt.tm_hour, lt.tm_min,
                 night_off ? "screen off" : "dim");
    }
    /* Ticket 20: someone tapped the dark screen at night: it stays on while
     * they use it, and goes dark again 5 minutes after the last touch.   */
    if (night_mode && night_off && !screen_dark && lv_disp_get_inactive_time(NULL) > NIGHT_REDARK_MS) {
        screen_off_cb(NULL);
        night_darkened = true;
    }
}

/* --- Screen layout (spec Part 5.1, 800 x 480 landscape) ----------------------
 *   Radar  x 0..480,   y 0..480   circle d=460 centred (240,240), corners black
 *   List   x 488..800, y 0..300
 *   Detail x 488..644, y 308..480
 *   Status x 652..800, y 308..480                                            */
#define FONT_PANE  (&lv_font_montserrat_20)    /* 20 px: small panes, still >= 18 px */
#define FONT_BIG   (&lv_font_montserrat_24)
#define C_PANE     lv_color_hex(0x0b1220)
#define C_EDGE     lv_color_hex(0x25405f)
#define C_RADAR    lv_color_hex(0x1f8f5c)

/* A pane: a plain box at an exact position, with a thin border, no scrolling. */
static lv_obj_t *pane(int x, int y, int w, int h)
{
    lv_obj_t *p = lv_obj_create(lv_scr_act());
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_bg_color(p, C_PANE, 0);
    lv_obj_set_style_border_color(p, C_EDGE, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_radius(p, 6, 0);
    lv_obj_set_style_pad_all(p, 8, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

/* A label with font and colour in one call. */
static lv_obj_t *text(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

/* Range: 5 / 10 / 15 / 25 / 50 / 100 nm (5 and 15 since ticket 17, for
 * gliders), saved in NVS as "rng".                                       */
static const uint8_t RANGES_NM[] = { 5, 10, 15, 25, 50, 100 };
#define RANGE_COUNT (sizeof(RANGES_NM) / sizeof(RANGES_NM[0]))
static lv_obj_t *range_btn_label;

/* --- The radar picture ---------------------------------------------------------
 * A canvas is an image you draw on: 480 x 480 pixels x 2 bytes = 460,800 bytes,
 * too big for internal RAM, so it lives in PSRAM. We draw the background
 * (rings, ticks, compass, distances, centre) once, and again only when the
 * range changes. Angles: 0 = north, clockwise, like a compass.               */
#define RADAR_SIZE 480
#define RADAR_CX   240
#define RADAR_CY   240
#define RADAR_R    230                    /* outer ring: d = 460, as the spec says */

/* The radar's centre: an airport from airports.c. EGBB until you pick another.
 * (Ticket 18 remembers your choice through a reboot.)                       */
static const airport_t *centre;
static lv_obj_t *radar_canvas;
static int wx_arrow_deg = -1;                /* ticket 23: where the wind comes from (the arrow); -1: none */
#define WIND_FROM_SOUTH(d) ((d) > 90 && (d) < 270)   /* ... then the code goes above the runways */
static lv_color_t *radar_buf;

/* A point 'r' pixels from the centre at compass bearing 'deg'.
 * (Ticket 13: r may have a fraction, for aircraft gliding a pixel at a time.) */
static void radar_point(float r, float deg, lv_point_t *p)
{
    float a = deg * (float)M_PI / 180.0f;
    p->x = RADAR_CX + (lv_coord_t)lroundf(r * sinf(a));
    p->y = RADAR_CY - (lv_coord_t)lroundf(r * cosf(a));   /* screen y grows downwards */
}

static void radar_draw_background(void)
{
    if (radar_canvas == NULL) return;
    int64_t t0 = esp_timer_get_time();
    lv_canvas_fill_bg(radar_canvas, lv_color_black(), LV_OPA_COVER);

    lv_draw_arc_dsc_t ring;                                 /* 3 rings: 1/3, 2/3, full range */
    lv_draw_arc_dsc_init(&ring);
    ring.color = C_RADAR;
    ring.width = 2;
    for (int i = 1; i <= 3; i++) {
        ring.opa = (i == 3) ? LV_OPA_COVER : LV_OPA_60;
        lv_canvas_draw_arc(radar_canvas, RADAR_CX, RADAR_CY, RADAR_R * i / 3, 0, 360, &ring);
    }

    lv_draw_line_dsc_t tick;                                /* ticks: every 10 deg, longer every 30 */
    lv_draw_line_dsc_init(&tick);
    tick.color = C_RADAR;
    tick.width = 2;
    for (int deg = 0; deg < 360; deg += 10) {
        lv_point_t p[2];
        radar_point(RADAR_R, deg, &p[0]);
        radar_point(RADAR_R - (deg % 30 == 0 ? 14 : 6), deg, &p[1]);
        lv_canvas_draw_line(radar_canvas, p, 2, &tick);
    }

    lv_draw_label_dsc_t lbl;                                /* N E S W just inside the ring */
    lv_draw_label_dsc_init(&lbl);
    lbl.color = C_RADAR;
    lbl.font = FONT_BIG;
    static const char *DIRS[] = { "N", "E", "S", "W" };
    for (int i = 0; i < 4; i++) {
        lv_point_t p;
        radar_point(RADAR_R - 34, i * 90, &p);
        lv_canvas_draw_text(radar_canvas, p.x - 9, p.y - 13, 24, &lbl, DIRS[i]);
    }

    lbl.font = FONT_PANE;                                   /* ring distances, along 45 deg */
    lbl.color = lv_palette_main(LV_PALETTE_GREEN);
    for (int i = 1; i <= 3; i++) {
        char d[8];
        float nm = RANGES_NM[range_idx] * i / 3.0f;
        snprintf(d, sizeof(d), nm < 10 ? "%.1f" : "%.0f", nm);
        lv_point_t p;
        radar_point(RADAR_R * i / 3, 45, &p);
        lv_canvas_draw_text(radar_canvas, p.x + 4, p.y - 22, 60, &lbl, d);
    }

    /* The centre: the airport's code under its runway diagram (stage 4: the
     * runways themselves are drawn by their own object, above the aircraft).
     * Ticket 23: above it instead when the wind arrow comes from the south. */
    lbl.align = LV_TEXT_ALIGN_CENTER;
    lv_canvas_draw_text(radar_canvas, RADAR_CX - 40, WIND_FROM_SOUTH(wx_arrow_deg) ? RADAR_CY - 54 : RADAR_CY + 30, 80, &lbl, centre->code);
    lbl.align = LV_TEXT_ALIGN_LEFT;

    lbl.color = lv_palette_main(LV_PALETTE_GREY);           /* adsb.fi's terms: credit them */
    lv_canvas_draw_text(radar_canvas, 6, RADAR_SIZE - 26, 160, &lbl, "Data: adsb.fi");

    lv_obj_invalidate(radar_canvas);                        /* tell LVGL to repaint it */
    ESP_LOGI(TAG, "Radar background drawn for %u nm in %" PRId64 " ms",
             RANGES_NM[range_idx], (esp_timer_get_time() - t0) / 1000);
}

/* --- The sweep ---------------------------------------------------------------------
 * One bright beam and a tail of fainter lines behind it, turning once every
 * 4 seconds. 12.5 frames a second is plenty for a sweep (the spec says 10-15).
 *
 * Ticket 13: the 13 lines are now drawn by ONE object that paints them itself
 * (a draw event), and each frame we tell LVGL exactly which box changed: the
 * centre plus every line's far end, before and after the move. Before, each
 * line was its own lv_line object, and an lv_line's area always starts at its
 * top-left corner (0, 0 here) and reaches its furthest point. So every frame
 * LVGL repainted from the screen's corner out to the lines: about 115,000
 * pixels, nearly the whole radar. Now it is about 39,000.                  */
#define SWEEP_PERIOD_MS 4000
#define SWEEP_FRAME_MS    80
#define SWEEP_TAIL        12                 /* fading lines behind the beam */
#define SWEEP_TAIL_STEP 2.5f                 /* degrees between them        */
#define SWEEP_STEP_DEG  (360.0f * SWEEP_FRAME_MS / SWEEP_PERIOD_MS)   /* 7.2 per frame */
#define FRAME_BUDGET_MS   70

static lv_obj_t *sweep_obj;                  /* one transparent 480 x 480 object */
static float sweep_deg;
static uint32_t frames;
static int64_t frame_us_total, frame_us_max, stats_since;
static lv_timer_t *sweep_timer;

/* Ticket 13: LVGL tells us after every refresh how many pixels it redrew.
 * Time per frame mostly follows this number, so it says where time goes. */
static uint64_t refr_px;

static void refr_monitor_cb(lv_disp_drv_t *drv, uint32_t ms, uint32_t px)
{
    refr_px += px;                               /* add up; the report divides by frames */
}

static void blips_glow(int64_t now, bool sweep_running);   /* with the aircraft, below */

/* Run the sweep only when it is switched on AND someone can see it. */
static void sweep_update_running(void)
{
    bool run = sweep_on && !screen_dark && sweep_timer;
    if (sweep_obj) {
        if (run) lv_obj_clear_flag(sweep_obj, LV_OBJ_FLAG_HIDDEN);
        else     lv_obj_add_flag(sweep_obj, LV_OBJ_FLAG_HIDDEN);
    }
    if (sweep_timer) {
        if (run) lv_timer_resume(sweep_timer);
        else     lv_timer_pause(sweep_timer);
    }
    blips_glow(esp_timer_get_time(), run);       /* no sweep: every aircraft bright */
    stats_since = esp_timer_get_time();          /* fresh statistics after a change */
    frames = 0;
    frame_us_total = frame_us_max = 0;
    refr_px = 0;
}

/* Grow box 'a' to hold the whole sweep at angle 'deg': its lines start at the
 * centre (already in the box) and end at these points.                    */
static void sweep_box_add(float deg, lv_area_t *a)
{
    for (int i = 0; i <= SWEEP_TAIL; i++) {
        lv_point_t p;
        radar_point(RADAR_R - 2, deg - i * SWEEP_TAIL_STEP, &p);
        a->x1 = LV_MIN(a->x1, p.x);
        a->y1 = LV_MIN(a->y1, p.y);
        a->x2 = LV_MAX(a->x2, p.x);
        a->y2 = LV_MAX(a->y2, p.y);
    }
}

/* LVGL calls this when it repaints any part of the sweep object. It draws all
 * 13 lines; LVGL clips them to the part being repainted. The radar sits at
 * the screen's top-left, so radar pixels and screen pixels are the same.  */
static void sweep_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_palette_lighten(LV_PALETTE_GREEN, 2);
    lv_point_t c = { RADAR_CX, RADAR_CY };
    for (int i = SWEEP_TAIL; i >= 0; i--) {     /* faintest first, so the beam ends on top */
        lv_point_t p;
        radar_point(RADAR_R - 2, sweep_deg - i * SWEEP_TAIL_STEP, &p);
        d.width = (i == 0) ? 3 : 2;
        d.opa = (lv_opa_t)(220 - i * 200 / SWEEP_TAIL);   /* fades out */
        lv_draw_line(ctx, &d, &c, &p);
    }
}

static void sweep_create(void)
{
    sweep_obj = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(sweep_obj);                 /* no background, no border */
    lv_obj_set_pos(sweep_obj, 0, 0);
    lv_obj_set_size(sweep_obj, RADAR_SIZE, RADAR_SIZE);
    lv_obj_clear_flag(sweep_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(sweep_obj, sweep_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    stats_since = esp_timer_get_time();
}

/* Runs in the LVGL task every 80 ms: move the sweep, repaint just the box it
 * moved through, draw at once, time it.                                   */
static void sweep_timer_cb(lv_timer_t *t)
{
    int64_t t0 = esp_timer_get_time();
    lv_area_t box = { RADAR_CX, RADAR_CY, RADAR_CX, RADAR_CY };
    sweep_box_add(sweep_deg, &box);                     /* where it was ...        */
    sweep_deg = fmodf(sweep_deg + SWEEP_STEP_DEG, 360.0f);
    sweep_box_add(sweep_deg, &box);                     /* ... and where it is now */
    box.x1 -= 3;                                        /* the lines' width        */
    box.y1 -= 3;
    box.x2 += 3;
    box.y2 += 3;
    lv_obj_invalidate_area(sweep_obj, &box);            /* repaint only this box   */
    blips_glow(t0, true);                               /* light up what it passed */
    lv_refr_now(NULL);                         /* draw this frame now, so we can time it */
    int64_t us = esp_timer_get_time() - t0;

    frames++;
    frame_us_total += us;
    if (us > frame_us_max) frame_us_max = us;
    if (t0 - stats_since >= 5000000) {         /* report every 5 seconds */
        float secs = (t0 - stats_since) / 1e6f;
        int64_t avg_ms = frame_us_total / frames / 1000;
        ESP_LOGI(TAG, "Radar: %.1f fps, frame %" PRId64 " ms average, %" PRId64 " ms worst, %u k pixels a frame",
                 frames / secs, avg_ms, frame_us_max / 1000, (unsigned)(refr_px / frames / 1000));
        if (avg_ms > FRAME_BUDGET_MS) {
            ESP_LOGW(TAG, "Radar frames over the %d ms budget: the screen may feel sluggish", FRAME_BUDGET_MS);
        }
        frames = 0;
        frame_us_total = frame_us_max = 0;
        refr_px = 0;
        stats_since = t0;
    }
}

/* --- The airport's runways (ticket 18, stage 4) -----------------------------------
 * Instead of a cross at the centre: the airport's runways, as a small
 * diagram generated with the airport table (tools/make_airports.py): how
 * many, which way they point, and their relative lengths. Not to scale, so
 * it reads the same at 5 nm and at 100 nm. Its own object, created after
 * the aircraft, so it is drawn on top of them; not clickable, so a tap
 * still reaches an aircraft underneath.                                   */
#define RWY_SCALE 0.9f                       /* diagram units -> pixels: at most 25 px each way */
static lv_obj_t *rwy_obj;

/* Ticket 23, stage 3: the wind on the radar. An arrow on the side the wind
 * comes FROM, pointing at the airport, with its speed ("12", "12G22"); and
 * the runway it favours (most headwind) drawn green. Fainter when the
 * report is a stand-in's (another airport's) or over 90 minutes old.
 * Set by wx_radar_update(), with the weather, below.                     */
#define WIND_TIP_R   34                      /* just clear of the runways (25 px + edge) */
#define WIND_TAIL_R  60
#define WIND_TEXT_R  76
static int  wx_fav = -1;                     /* the favoured runway: its index at the centre, or -1 */
/* Ticket 24: the runway in use (from the traffic: runway_use.c), as the
 * radar shows it: a bar across the end they start from (landing or taking
 * off), and its name beside the airport's code. Amber with a tailwind.  */
static ru_result_t *use;                     /* the latest answer, in PSRAM */
static int  use_rwy = -1;                    /* what the radar shows: runway index, or -1 */
static uint8_t use_end;
static char use_names[16];
static bool use_tail;
static void use_take(const adsb_batch_t *b);  /* below, with the weather */
static void use_radar_update(void);
static char wx_arrow_text[16];
static bool wx_arrow_dim;

static void wind_arrow_draw(lv_draw_ctx_t *ctx)
{
    if (wx_arrow_deg < 0) return;
    float a = wx_arrow_deg * (float)M_PI / 180.0f, sn = sinf(a), cs = cosf(a);
    lv_point_t tail, tip;
    radar_point(WIND_TAIL_R, wx_arrow_deg, &tail);
    radar_point(WIND_TIP_R, wx_arrow_deg, &tip);
    /* the head: two points 10 px back from the tip, 6 px either side of the shaft */
    float bx = RADAR_CX + (WIND_TIP_R + 10) * sn, by = RADAR_CY - (WIND_TIP_R + 10) * cs;
    lv_point_t h1 = { (lv_coord_t)lroundf(bx + 6 * cs), (lv_coord_t)lroundf(by + 6 * sn) };
    lv_point_t h2 = { (lv_coord_t)lroundf(bx - 6 * cs), (lv_coord_t)lroundf(by - 6 * sn) };
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    for (int pass = 0; pass < 2; pass++) {               /* a dark edge first, like the runways */
        d.color = pass ? lv_palette_main(LV_PALETTE_CYAN) : lv_color_black();
        d.width = pass ? 3 : 6;
        d.opa = pass ? (wx_arrow_dim ? LV_OPA_50 : LV_OPA_COVER) : LV_OPA_60;
        lv_draw_line(ctx, &d, &tail, &tip);
        lv_draw_line(ctx, &d, &h1, &tip);
        lv_draw_line(ctx, &d, &h2, &tip);
    }
    lv_point_t tp;
    radar_point(WIND_TEXT_R, wx_arrow_deg, &tp);
    lv_area_t box = { tp.x - 34, tp.y - 10, tp.x + 34, tp.y + 10 };
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_16;
    l.color = lv_palette_main(LV_PALETTE_CYAN);
    l.opa = wx_arrow_dim ? LV_OPA_50 : LV_OPA_COVER;
    l.align = LV_TEXT_ALIGN_CENTER;
    lv_draw_label(ctx, &l, &box, wx_arrow_text, NULL);
}

static void rwy_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    wind_arrow_draw(ctx);                                   /* ticket 23: the wind, outside the runways */
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    if (centre == NULL || centre->rwy_count == 0) {         /* no runways known: the old cross */
        d.color = lv_palette_main(LV_PALETTE_GREEN);
        d.width = 2;
        lv_point_t h1 = { RADAR_CX - 8, RADAR_CY }, h2 = { RADAR_CX + 8, RADAR_CY };
        lv_point_t v1 = { RADAR_CX, RADAR_CY - 8 }, v2 = { RADAR_CX, RADAR_CY + 8 };
        lv_draw_line(ctx, &d, &h1, &h2);
        lv_draw_line(ctx, &d, &v1, &v2);
        return;
    }
    for (int pass = 0; pass < 2; pass++) {                  /* a dark edge first, then the runway */
        d.color = pass ? lv_color_hex(0xcfd8dc) : lv_color_black();
        d.width = pass ? 4 : 7;
        d.opa = pass ? LV_OPA_COVER : LV_OPA_70;
        for (int i = 0; i < centre->rwy_count; i++) {
            const runway_t *r = &RUNWAYS[centre->rwy_first + i];
            if (pass) d.color = i == wx_fav ? lv_palette_lighten(LV_PALETTE_GREEN, 1) : lv_color_hex(0xcfd8dc);   /* ticket 23 */
            lv_point_t p1 = { RADAR_CX + (lv_coord_t)lroundf(r->x1 * RWY_SCALE), RADAR_CY + (lv_coord_t)lroundf(r->y1 * RWY_SCALE) };
            lv_point_t p2 = { RADAR_CX + (lv_coord_t)lroundf(r->x2 * RWY_SCALE), RADAR_CY + (lv_coord_t)lroundf(r->y2 * RWY_SCALE) };
            lv_draw_line(ctx, &d, &p1, &p2);
        }
    }
    if (use_rwy < 0 || use_rwy >= centre->rwy_count) return;
    /* Ticket 24: the runway in use. A bar across the end they start from:
     * (x1, y1) is the 'le' end (runway_info_t), where "15" starts; "33"
     * starts from the other end.                                          */
    const runway_t *r = &RUNWAYS[centre->rwy_first + use_rwy];
    float x1 = r->x1 * RWY_SCALE, y1 = r->y1 * RWY_SCALE, x2 = r->x2 * RWY_SCALE, y2 = r->y2 * RWY_SCALE;
    if (use_end) { float t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }
    float len = hypotf(x2 - x1, y2 - y1);
    lv_color_t c = use_tail ? lv_palette_main(LV_PALETTE_AMBER) : lv_color_white();
    if (len > 1) {
        float ux = (x2 - x1) / len, uy = (y2 - y1) / len;  /* along the runway, their way */
        lv_point_t b1 = { RADAR_CX + (lv_coord_t)lroundf(x1 - 6 * uy), RADAR_CY + (lv_coord_t)lroundf(y1 + 6 * ux) };
        lv_point_t b2 = { RADAR_CX + (lv_coord_t)lroundf(x1 + 6 * uy), RADAR_CY + (lv_coord_t)lroundf(y1 - 6 * ux) };
        for (int pass = 0; pass < 2; pass++) {
            d.color = pass ? c : lv_color_black();
            d.width = pass ? 3 : 6;
            d.opa = pass ? LV_OPA_COVER : LV_OPA_70;
            lv_draw_line(ctx, &d, &b1, &b2);
        }
    }
    lv_point_t sz;                                          /* the name, just after the code */
    lv_txt_get_size(&sz, centre->code, FONT_PANE, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_coord_t y = WIND_FROM_SOUTH(wx_arrow_deg) ? RADAR_CY - 54 : RADAR_CY + 30;   /* where the code is */
    lv_area_t box = { RADAR_CX + sz.x / 2 + 6, y + 3, RADAR_CX + 111, y + 23 };
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_16;
    l.color = c;
    lv_draw_label(ctx, &l, &box, use_names, NULL);
}

static void banner_create(void);                 /* ticket 20: with the data status, below */

static void runways_create(void)
{
    rwy_obj = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(rwy_obj);
    lv_obj_set_size(rwy_obj, 224, 224);                     /* ticket 23: room for the wind arrow and its speed */
    lv_obj_set_pos(rwy_obj, RADAR_CX - 112, RADAR_CY - 112);
    lv_obj_clear_flag(rwy_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(rwy_obj, rwy_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

/* The aircraft table (traffic.h): used by the radar below and the list further down. */
static aircraft_t traffic[TRAFFIC_MAX];
static size_t traffic_n;
static int selected = -1;                       /* index into traffic[], -1 = none */

/* --- Aircraft on the radar ----------------------------------------------------------
 * Each aircraft is a small box holding a triangle (pointing along its track),
 * a callsign label, and a red dot used instead when it is beyond the range.
 * The boxes live in a transparent 480 x 480 layer over the canvas and sweep,
 * which also clips anything that would spill into the list pane.
 *
 * Ticket 13:
 *  - An aircraft KEEPS its blip from one update to the next (matched by its
 *    hex code), even though the list re-sorts every 5 s. Only newcomers and
 *    leavers change blips.
 *  - A blip changes only what changed (position, colour, text, ...). Every
 *    change makes LVGL repaint that spot, and with more than 32 spots in one
 *    frame LVGL gives up and repaints the whole screen.
 *  - Between updates each aircraft glides along its track (dead reckoning).
 *  - The sweep lights each aircraft up as it passes; it dims over 2 seconds. */
#define BLIP_C 15                                 /* icon centre inside its box */
#define BLIP_W 150                                /* box width: icon + callsign  */
#define DR_MAX_S 15                               /* never guess further ahead than STALE */
typedef struct {
    lv_obj_t  *box, *icon, *label, *dot;
    lv_point_t pts[5];                            /* the icon's outline: lv_line keeps a pointer */
    char       hex[7];                            /* which aircraft it shows; "" = free */
    int        ac;                                /* where that aircraft is in traffic[]; -1 = none */
    /* What is on the screen now, so that only changes are made: */
    bool       shown, fresh, inside, flip, sel;
    lv_coord_t x, y;
    float      brg;                               /* its bearing on screen, for the glow */
    int        track, cat;                        /* track and category drawn (ticket 17) */
    uint32_t   col;
    char       text[sizeof(traffic[0].callsign)];
    uint8_t    glow;                              /* 0 bright, 1 fading, 2 dim */
    int64_t    lit_us;                            /* when the sweep last passed over it */
    lv_coord_t tw;                                /* callsign width in pixels */
    bool       crowded, label_on;                 /* label hidden to avoid an overlap? */
    uint8_t    waits;                             /* turns its label has waited */
} blip_t;
static blip_t blips[TRAFFIC_MAX];
static lv_obj_t *radar_layer;
static int64_t fix_us;              /* when the current positions arrived; 0 = demo (no gliding) */

/* Colour by altitude (the spec, from mianos/adsb-monitor). Emergencies win.
 * Ticket 17: OGN traffic (gliders, mostly below 8,000 ft) gets finer bands,
 * and grey when it isn't moving (parked at the airfield).                */
static lv_color_t altitude_color(const aircraft_t *a)
{
    if (traffic_is_emergency(a)) return lv_palette_main(LV_PALETTE_RED);
    if (a->on_ground)            return lv_palette_main(LV_PALETTE_GREY);
    if (a->source == AC_SOURCE_OGN) {
        if (a->gs_kt < 5)        return lv_palette_main(LV_PALETTE_GREY);
        if (a->alt_ft < 1500)    return lv_palette_main(LV_PALETTE_ORANGE);
        if (a->alt_ft < 3000)    return lv_palette_main(LV_PALETTE_YELLOW);
        if (a->alt_ft < 5000)    return lv_palette_main(LV_PALETTE_GREEN);
        if (a->alt_ft < 8000)    return lv_palette_main(LV_PALETTE_BLUE);
        return lv_palette_main(LV_PALETTE_PURPLE);
    }
    if (a->alt_ft < 2000)        return lv_palette_main(LV_PALETTE_ORANGE);
    if (a->alt_ft < 10000)       return lv_palette_main(LV_PALETTE_YELLOW);
    if (a->alt_ft < 20000)       return lv_palette_main(LV_PALETTE_GREEN);
    if (a->alt_ft < 30000)       return lv_palette_main(LV_PALETTE_BLUE);
    return lv_palette_main(LV_PALETTE_PURPLE);
}

/* The icon's outline; returns how many points. Powered: a triangle, nose
 * 11 px ahead along the track, tail corners 9 px back. Ticket 17, gliders
 * (category 1): long straight wings across the track, and a fuselage.   */
static int icon_points(lv_point_t *p, float track_deg, int category)
{
    float t = track_deg * (float)M_PI / 180.0f;
    float fx = sinf(t), fy = -cosf(t);             /* forward, on screen */
    if (category == 1) {
        const float pts[5][2] = { { 0, -12 }, { 0, 12 }, { 0, 0 }, { 6, 0 }, { -10, 0 } };   /* {forward, right} */
        for (int i = 0; i < 5; i++) {               /* wing tip, wing tip, centre, nose, tail */
            p[i].x = BLIP_C + (lv_coord_t)lroundf(pts[i][0] * fx - pts[i][1] * fy);
            p[i].y = BLIP_C + (lv_coord_t)lroundf(pts[i][0] * fy + pts[i][1] * fx);
        }
        return 5;
    }
    const float ang[3] = { track_deg, track_deg + 145.0f, track_deg - 145.0f };
    const int   len[3] = { 11, 9, 9 };
    for (int i = 0; i < 3; i++) {
        float r = ang[i] * (float)M_PI / 180.0f;
        p[i].x = BLIP_C + (lv_coord_t)lroundf(len[i] * sinf(r));
        p[i].y = BLIP_C - (lv_coord_t)lroundf(len[i] * cosf(r));
    }
    p[3] = p[0];                                   /* close the outline */
    return 4;
}

static void select_aircraft(int idx);          /* declared here, defined further down */

static void blip_clicked_cb(lv_event_t *e)
{
    const blip_t *b = &blips[(int)(intptr_t)lv_event_get_user_data(e)];
    if (b->ac >= 0) select_aircraft(b->ac);
}

/* Where is this aircraft now? Its last report, moved on along its track at
 * its ground speed for as long as the report is old: the time since it
 * arrived, plus how old it already was then (pos_age_s). Demo traffic and
 * aircraft on the ground stay put.                                        */
static void dr_position(const aircraft_t *a, int64_t now, double *lat, double *lon)
{
    *lat = a->lat;
    *lon = a->lon;
    if (fix_us == 0 || a->on_ground || a->gs_kt == 0) return;
    float secs = (now - fix_us) / 1e6f + a->pos_age_s;
    if (secs > DR_MAX_S) secs = DR_MAX_S;
    geo_move(a->lat, a->lon, a->track_deg, a->gs_kt * secs / 3600.0f, lat, lon);   /* knots x hours = nm */
}

/* --- The halo (lesson 19; ticket 21, stage 3: twice the icon) ------------------------
 * One halo, shared: only one aircraft is selected at a time. It lives on the
 * radar layer, not inside an aircraft's 30 px box (which would clip it), and
 * is made before the aircraft, so it sits under them. 44 px across, about
 * twice the icon: 20% over the whole circle, 25% more over the middle 30 px,
 * so it fades towards the edge. It follows its aircraft as it moves.       */
#define HALO_D 44
static lv_obj_t *halo;
static lv_coord_t halo_x = -1000, halo_y = -1000;
static uint32_t halo_col;

static void halo_create(void)
{
    halo = lv_obj_create(radar_layer);
    lv_obj_remove_style_all(halo);
    lv_obj_set_size(halo, HALO_D, HALO_D);
    lv_obj_set_style_radius(halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(halo, LV_OPA_20, 0);
    lv_obj_clear_flag(halo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);   /* taps reach the aircraft */
    lv_obj_add_flag(halo, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *core = lv_obj_create(halo);
    lv_obj_remove_style_all(core);
    lv_obj_set_size(core, 30, 30);
    lv_obj_center(core);
    lv_obj_set_style_radius(core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(core, LV_OPA_30, 0);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_CLICKABLE);
}

/* Put the halo on blip b (centred on its icon, in its colour); only what changed. */
static void halo_follow(const blip_t *b)
{
    lv_coord_t x = b->x + (b->flip ? BLIP_W - 2 * BLIP_C : 0) + BLIP_C - HALO_D / 2;
    lv_coord_t y = b->y + BLIP_C - HALO_D / 2;
    if (x != halo_x || y != halo_y) { lv_obj_set_pos(halo, x, y); halo_x = x; halo_y = y; }
    if (b->col != halo_col) {
        lv_color_t c = lv_color_hex(b->col & 0xFFFFFF);
        lv_obj_set_style_bg_color(halo, c, 0);
        lv_obj_set_style_bg_color(lv_obj_get_child(halo, 0), c, 0);
        halo_col = b->col;
    }
}

/* After a selection change, or everything moved: on the selected one, or hidden. */
static void halo_update(void)
{
    if (halo == NULL) return;
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        if (blips[s].shown && blips[s].sel) {
            halo_follow(&blips[s]);
            lv_obj_clear_flag(halo, LV_OBJ_FLAG_HIDDEN);
            return;
        }
    }
    lv_obj_add_flag(halo, LV_OBJ_FLAG_HIDDEN);
}

/* The selected aircraft gets a thicker outline (and the halo, above). */
static void blip_select_state(blip_t *b)
{
    bool sel = b->ac >= 0 && b->ac == selected;
    if (!b->fresh && sel == b->sel) return;
    lv_obj_set_style_line_width(b->icon, sel ? 4 : 3, 0);
    if (sel) lv_obj_move_foreground(b->box);      /* on top of its neighbours */
    b->sel = sel;
}

/* --- Trails ------------------------------------------------------------------------
 * A breadcrumb trail behind each aircraft: where it was over the last 3
 * minutes, one point every 10 s, fading with age (the spec). Trails are kept
 * by hex code, in PSRAM, so an aircraft keeps its trail when the list
 * re-sorts; a trail is forgotten 60 s after its aircraft was last seen.
 * Each trail is three lines: older (faint), newer, and a short tip from the
 * newest point to where the aircraft is now. Mostly only the tip changes.
 * Lesson from the sweep: an lv_line's area runs from its own top-left corner
 * to its furthest point, so each line is placed AT the corner of its points,
 * with the points measured from there. LVGL then repaints just that box. */
#define TRAIL_POINTS    18                        /* 3 minutes ...          */
#define TRAIL_STEP_S    10                        /* ... one point every 10 s */
#define TRAIL_SLOTS     40                        /* more than 30: aircraft come and go */
#define TRAIL_FORGET_S  60                        /* spec: forget after 60 s unseen */
#define TRAIL_PIECE_MAX (TRAIL_POINTS / 2 + 1)
typedef struct {
    char    hex[7];                               /* "" = free */
    uint8_t n;                                    /* points stored, oldest first */
    int64_t added_us, seen_us;
    double  lat[TRAIL_POINTS], lon[TRAIL_POINTS];
} trail_t;
typedef struct {
    lv_obj_t  *line;
    lv_point_t pts[TRAIL_PIECE_MAX];              /* lv_line keeps a pointer: kept here */
    uint8_t    n;                                 /* 0 = hidden */
    lv_coord_t x, y;
    uint32_t   col;
    lv_opa_t   opa;
} trail_piece_t;
static trail_t *trails;                           /* TRAIL_SLOTS, in PSRAM */
static trail_piece_t (*trail_lines)[3];           /* 3 per blip, in PSRAM */

static trail_t *trail_find(const char *hex)
{
    for (int k = 0; trails && hex[0] && k < TRAIL_SLOTS; k++) {
        if (strcmp(trails[k].hex, hex) == 0) return &trails[k];
    }
    return NULL;
}

/* A new batch arrived: every aircraft adds a point if its last is 10 s old;
 * trails of aircraft not seen for 60 s are forgotten.                     */
static void trails_update(int64_t now)
{
    if (trails == NULL) return;
    for (size_t i = 0; i < traffic_n; i++) {
        const aircraft_t *a = &traffic[i];
        trail_t *t = trail_find(a->hex);
        if (t == NULL) {                          /* new: a free slot, or the stalest one */
            t = &trails[0];
            for (int k = 0; k < TRAIL_SLOTS; k++) {
                if (trails[k].hex[0] == '\0') {
                    t = &trails[k];
                    break;
                }
                if (trails[k].seen_us < t->seen_us) t = &trails[k];
            }
            memset(t, 0, sizeof(*t));
            memcpy(t->hex, a->hex, sizeof(t->hex));
        }
        t->seen_us = now;
        if (t->n > 0 && now - t->added_us < TRAIL_STEP_S * 1000000LL) continue;
        if (t->n == TRAIL_POINTS) {               /* full: the oldest point drops off */
            memmove(t->lat, t->lat + 1, (TRAIL_POINTS - 1) * sizeof(double));
            memmove(t->lon, t->lon + 1, (TRAIL_POINTS - 1) * sizeof(double));
            t->n--;
        }
        t->lat[t->n] = a->lat;
        t->lon[t->n] = a->lon;
        t->n++;
        t->added_us = now;
    }
    for (int k = 0; k < TRAIL_SLOTS; k++) {
        if (trails[k].hex[0] && now - trails[k].seen_us > TRAIL_FORGET_S * 1000000LL) {
            trails[k].hex[0] = '\0';
            trails[k].n = 0;
        }
    }
}

/* Where (lat, lon) is on the radar, in pixels; false if beyond the range. */
static bool radar_xy(double lat, double lon, lv_point_t *p)
{
    float dist, brg;
    geo_flat(centre->lat, centre->lon, lat, lon, &dist, &brg);
    float range = RANGES_NM[range_idx];
    radar_point(LV_MIN(dist, range) / range * RADAR_R, brg, p);
    return dist <= range;
}

/* Set one trail line to these screen points (hide it if fewer than 2),
 * changing only what changed.                                            */
static void trail_piece_set(trail_piece_t *tp, const lv_point_t *p, int n, lv_color_t col, lv_opa_t opa)
{
    if (n < 2) {
        if (tp->n) {
            lv_obj_add_flag(tp->line, LV_OBJ_FLAG_HIDDEN);
            tp->n = 0;
        }
        return;
    }
    lv_coord_t x = p[0].x, y = p[0].y;           /* the box's top-left corner ... */
    for (int i = 1; i < n; i++) {
        x = LV_MIN(x, p[i].x);
        y = LV_MIN(y, p[i].y);
    }
    x -= 2;                                       /* ... with room for the line's width */
    y -= 2;
    lv_point_t rel[TRAIL_PIECE_MAX];
    for (int i = 0; i < n; i++) {
        rel[i].x = p[i].x - x;                    /* points measured from the corner */
        rel[i].y = p[i].y - y;
    }
    if (n != tp->n || x != tp->x || y != tp->y || memcmp(rel, tp->pts, n * sizeof(lv_point_t)) != 0) {
        if (tp->n == 0) lv_obj_clear_flag(tp->line, LV_OBJ_FLAG_HIDDEN);
        memcpy(tp->pts, rel, n * sizeof(lv_point_t));
        lv_obj_set_pos(tp->line, x, y);
        lv_line_set_points(tp->line, tp->pts, n);
        tp->n = n;
        tp->x = x;
        tp->y = y;
    }
    if (lv_color_to32(col) != tp->col) {
        lv_obj_set_style_line_color(tp->line, col, 0);
        tp->col = lv_color_to32(col);
    }
    if (opa != tp->opa) {
        lv_obj_set_style_line_opa(tp->line, opa, 0);
        tp->opa = opa;
    }
}

/* Draw blip s's trail up to 'now_pt' (where the aircraft is drawn now).
 * Only the part inside the range ring is drawn; none for edge dots.      */
static void trail_show(int s, const lv_point_t *now_pt, bool inside, lv_color_t col)
{
    if (trail_lines == NULL) return;
    const trail_t *t = (inside && blips[s].ac >= 0) ? trail_find(blips[s].hex) : NULL;
    lv_point_t q[TRAIL_POINTS];
    int m = 0;                                    /* points inside the ring, oldest first */
    if (t) {
        int j = t->n;
        while (j > 0 && radar_xy(t->lat[j - 1], t->lon[j - 1], &q[j - 1])) j--;   /* newest back */
        m = t->n - j;
        memmove(q, q + j, m * sizeof(lv_point_t));
    }
    int half = (m - 1) / 2;                       /* older: 0..half, newer: half..m-1 */
    trail_piece_set(&trail_lines[s][0], q, m >= 2 ? half + 1 : 0, col, LV_OPA_30);
    trail_piece_set(&trail_lines[s][1], q + half, m >= 2 ? m - half : 0, col, LV_OPA_50);
    lv_point_t tip[2];
    if (m >= 1) {
        tip[0] = q[m - 1];
        tip[1] = *now_pt;
    }
    trail_piece_set(&trail_lines[s][2], tip, m >= 1 ? 2 : 0, col, LV_OPA_50);
}

static void trails_create(void)
{
    trails = heap_caps_calloc(TRAIL_SLOTS, sizeof(trail_t), MALLOC_CAP_SPIRAM);
    trail_lines = heap_caps_calloc(TRAFFIC_MAX, sizeof(*trail_lines), MALLOC_CAP_SPIRAM);
    if (trails == NULL || trail_lines == NULL) {
        ESP_LOGE(TAG, "No PSRAM for trails: running without them");
        free(trails);
        free(trail_lines);
        trails = NULL;
        trail_lines = NULL;
        return;
    }
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        for (int k = 0; k < 3; k++) {
            lv_obj_t *l = lv_line_create(radar_layer);   /* before the blips: underneath them */
            lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_line_width(l, 2, 0);
            lv_obj_set_style_line_rounded(l, true, 0);
            trail_lines[s][k].line = l;
        }
    }
}

/* The label is shown when the aircraft is inside the ring and not crowded out. */
static void blip_label_state(blip_t *b)
{
    bool on = b->inside && !b->crowded;
    if (!b->fresh && on == b->label_on) return;
    if (on) lv_obj_clear_flag(b->label, LV_OBJ_FLAG_HIDDEN);
    else    lv_obj_add_flag(b->label, LV_OBJ_FLAG_HIDDEN);
    b->label_on = on;
}

/* Show blip 's' where its aircraft is now (or hide it if it is free),
 * changing only what changed.                                              */
static void blip_show(int s, int64_t now)
{
    blip_t *b = &blips[s];
    if (radar_layer == NULL) return;
    if (b->ac < 0) {
        if (b->shown) {
            lv_obj_add_flag(b->box, LV_OBJ_FLAG_HIDDEN);
            b->shown = false;
        }
        trail_show(s, NULL, false, lv_color_black());   /* and its trail */
        return;
    }
    const aircraft_t *a = &traffic[b->ac];
    double lat, lon;
    float dist, brg;
    dr_position(a, now, &lat, &lon);
    geo_flat(centre->lat, centre->lon, lat, lon, &dist, &brg);
    float range = RANGES_NM[range_idx];
    bool inside = dist <= range;
    lv_point_t p;
    radar_point(inside ? dist / range * RADAR_R : RADAR_R, brg, &p);   /* nm -> pixels */
    b->brg = brg;

    bool flip = p.x > RADAR_SIZE - BLIP_W;       /* near the right edge: label on the left */
    int icon_x = flip ? BLIP_W - 2 * BLIP_C : 0; /* icon's place inside the box */
    if (b->fresh || flip != b->flip) {
        lv_obj_set_pos(b->icon, icon_x, 0);
        lv_obj_set_pos(b->dot, icon_x + BLIP_C - 5, BLIP_C - 5);
        lv_obj_set_pos(b->label, flip ? 0 : 2 * BLIP_C + 2, 3);
        lv_obj_set_style_text_align(b->label, flip ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        b->flip = flip;
    }
    lv_coord_t x = p.x - icon_x - BLIP_C, y = p.y - BLIP_C;
    if (b->fresh || x != b->x || y != b->y) {    /* most of the time: only this */
        lv_obj_set_pos(b->box, x, y);
        b->x = x;
        b->y = y;
    }
    if (b->fresh || inside != b->inside) {
        if (inside) {
            lv_obj_clear_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(b->dot, LV_OBJ_FLAG_HIDDEN);
        } else {                                   /* beyond range: red dot on the edge */
            lv_obj_add_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(b->dot, LV_OBJ_FLAG_HIDDEN);
        }
        b->inside = inside;
    }
    blip_label_state(b);
    if (b->sel && halo && !b->fresh) halo_follow(b);   /* stage 3: the halo goes with it */
    if (inside) {
        lv_color_t col = altitude_color(a);
        if (b->fresh || a->track_deg != b->track || a->category != b->cat) {
            int np = icon_points(b->pts, a->track_deg, a->category);
            lv_line_set_points(b->icon, b->pts, np);
            b->track = a->track_deg;
            b->cat = a->category;
        }
        if (b->fresh || lv_color_to32(col) != b->col) {
            lv_obj_set_style_line_color(b->icon, col, 0);
            lv_obj_set_style_text_color(b->label, col, 0);
            b->col = lv_color_to32(col);
        }
        if (b->fresh || strcmp(a->callsign, b->text) != 0) {
            lv_label_set_text(b->label, a->callsign);
            strlcpy(b->text, a->callsign, sizeof(b->text));
            lv_point_t size;                       /* its width, for the overlap check */
            lv_txt_get_size(&size, a->callsign, FONT_PANE, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            b->tw = size.x;
        }
    }
    trail_show(s, &p, inside, altitude_color(a));
    blip_select_state(b);
    if (!b->shown) {
        lv_obj_clear_flag(b->box, LV_OBJ_FLAG_HIDDEN);
        b->shown = true;
    }
    b->fresh = false;
}

/* Give every aircraft in traffic[] a blip. Aircraft already on the radar keep
 * theirs (same hex code), whatever their new place in the list; newcomers
 * take a free blip; blips of aircraft that have gone become free.          */
static void blips_assign(void)
{
    bool has_blip[TRAFFIC_MAX] = { false };
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        blip_t *b = &blips[s];
        b->ac = -1;
        for (size_t i = 0; b->hex[0] && i < traffic_n; i++) {
            if (!has_blip[i] && strcmp(traffic[i].hex, b->hex) == 0) {
                b->ac = (int)i;                    /* same aircraft, maybe a new row */
                has_blip[i] = true;
                break;
            }
        }
        if (b->ac < 0) b->hex[0] = '\0';           /* it has gone: the blip is free */
    }
    int s = 0;
    for (size_t i = 0; i < traffic_n; i++) {
        if (has_blip[i]) continue;
        while (s < TRAFFIC_MAX && blips[s].ac >= 0) s++;   /* the next free blip */
        if (s == TRAFFIC_MAX) break;                       /* can't happen: 30 and 30 */
        blip_t *b = &blips[s];
        b->ac = (int)i;
        memcpy(b->hex, traffic[i].hex, sizeof(b->hex));
        b->fresh = true;                           /* a different aircraft: set everything */
        b->glow = UINT8_MAX;
        b->lit_us = 0;
        b->crowded = false;
        b->waits = 0;
    }
}

/* Selection changed: update the (at most two) blips whose state differs. */
static void blips_highlight(void)
{
    for (int s = 0; s < TRAFFIC_MAX && radar_layer; s++) {
        if (blips[s].shown) blip_select_state(&blips[s]);
    }
    halo_update();                                 /* stage 3 */
}

/* The sweep lights an aircraft up as it passes over it; it dims over 2 s.
 * Called every sweep frame. Only blips whose step changes are touched: a
 * spot or two per frame.                                                  */
static const lv_opa_t GLOW_OPA[] = { LV_OPA_COVER, LV_OPA_80, LV_OPA_60 };

static void blips_glow(int64_t now, bool sweep_running)
{
    for (int s = 0; s < TRAFFIC_MAX && radar_layer; s++) {
        blip_t *b = &blips[s];
        if (!b->shown) continue;
        uint8_t g = 0;                             /* no sweep, or selected: always bright */
        if (sweep_running && !b->sel) {
            float behind = fmodf(sweep_deg - b->brg + 360.0f, 360.0f);  /* degrees since the beam passed */
            if (behind < SWEEP_STEP_DEG) b->lit_us = now;               /* it just did */
            int64_t age = now - b->lit_us;
            g = age < 1000000 ? 0 : age < 2000000 ? 1 : 2;
        }
        if (g == b->glow) continue;
        lv_obj_set_style_line_opa(b->icon, GLOW_OPA[g], 0);
        lv_obj_set_style_text_opa(b->label, GLOW_OPA[g], 0);
        lv_obj_set_style_bg_opa(b->dot, GLOW_OPA[g], 0);
        b->glow = g;
    }
}

static void blips_create(void)
{
    radar_layer = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(radar_layer);
    lv_obj_set_pos(radar_layer, 0, 0);
    lv_obj_set_size(radar_layer, RADAR_SIZE, RADAR_SIZE);
    lv_obj_clear_flag(radar_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    trails_create();                                  /* first, so trails sit under the aircraft */
    halo_create();                                    /* stage 3: then the halo, still under them */
    for (int i = 0; i < TRAFFIC_MAX; i++) {          /* all 30, so live data can fill them */
        blip_t *b = &blips[i];
        b->ac = -1;
        b->fresh = true;
        b->glow = UINT8_MAX;
        b->box = lv_obj_create(radar_layer);
        lv_obj_remove_style_all(b->box);
        lv_obj_set_size(b->box, BLIP_W, 2 * BLIP_C);
        lv_obj_clear_flag(b->box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(b->box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);  /* hidden until used */
        lv_obj_add_event_cb(b->box, blip_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        b->icon = lv_line_create(b->box);
        lv_obj_set_style_line_width(b->icon, 3, 0);
        lv_obj_set_style_line_rounded(b->icon, true, 0);
        b->label = lv_label_create(b->box);
        lv_obj_set_style_text_font(b->label, FONT_PANE, 0);
        lv_obj_set_width(b->label, BLIP_W - 2 * BLIP_C - 4);
        lv_label_set_long_mode(b->label, LV_LABEL_LONG_CLIP);
        b->dot = lv_obj_create(b->box);
        lv_obj_remove_style_all(b->dot);
        lv_obj_set_size(b->dot, 10, 10);
        lv_obj_set_style_radius(b->dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(b->dot, lv_palette_main(LV_PALETTE_RED), 0);
        lv_obj_set_style_bg_opa(b->dot, LV_OPA_COVER, 0);
    }
}

/* Everything again, e.g. after the range or the centre changed. */
static void blips_place(void)
{
    if (radar_layer == NULL) return;
    blips_assign();
    int64_t now = esp_timer_get_time();
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        blips[s].fresh = true;
        blip_show(s, now);
    }
    halo_update();                                 /* stage 3 */
}

/* Gliding: every 100 ms, the next 3 blips move to where their aircraft is now.
 * Each blip moves once a second, and each refresh has only a few changed
 * spots (LVGL redraws every 30 ms). A blip whose pixel position hasn't
 * changed costs nothing: at 100 nm range a jet moves a pixel every 3 s.   */
#define MOTION_TICK_MS  100
#define MOTION_PER_TICK 3

static void motion_timer_cb(lv_timer_t *t)
{
    static int next;
    int64_t now = esp_timer_get_time();
    for (int k = 0; k < MOTION_PER_TICK; k++) {
        blip_show(next, now);
        next = (next + 1) % TRAFFIC_MAX;
    }
}

/* Labels that would overlap take turns (the spec: label-collision cycling).
 * Every 3 s: the selected aircraft's label first, then the others, those that
 * have waited longest first. A label that would overlap one already placed is
 * hidden this time, and so gets priority next time.                       */
#define DECLUTTER_MS 3000

static bool areas_overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static void declutter_timer_cb(lv_timer_t *t)
{
    int order[TRAFFIC_MAX], n = 0;
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        if (blips[s].shown && blips[s].inside) order[n++] = s;
    }
    for (int i = 1; i < n; i++) {                  /* sort: selected, then longest wait */
        int s = order[i], j = i;
        int key = blips[s].sel ? 1000 : blips[s].waits;
        while (j > 0 && (blips[order[j - 1]].sel ? 1000 : blips[order[j - 1]].waits) < key) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = s;
    }
    lv_area_t placed[TRAFFIC_MAX];
    int np = 0;
    for (int k = 0; k < n; k++) {
        blip_t *b = &blips[order[k]];
        lv_area_t r;                               /* where its text is on the screen */
        r.x1 = b->x + (b->flip ? (BLIP_W - 2 * BLIP_C - 4) - b->tw : 2 * BLIP_C + 2);
        r.y1 = b->y + 3;
        r.x2 = r.x1 + b->tw + 2;                   /* + a 2 px gap */
        r.y2 = r.y1 + 24;
        bool clash = false;
        for (int j = 0; j < np && !clash; j++) clash = areas_overlap(&r, &placed[j]);
        b->crowded = clash;
        if (clash) {
            if (b->waits < UINT8_MAX) b->waits++;
        } else {
            b->waits = 0;
            placed[np++] = r;
        }
        blip_label_state(b);
    }
}

static void show_range(void)
{
    lv_label_set_text_fmt(range_btn_label, "%u nm", RANGES_NM[range_idx]);
    radar_draw_background();                                 /* ring distances change with range */
    blips_place();                                           /* and so does where everyone sits */
    adsb_refresh_now();                                      /* and the fetch radius: ask now */
}

static void range_btn_cb(lv_event_t *e)           /* tap: next range, remember it */
{
    range_idx = (range_idx + 1) % RANGE_COUNT;
    show_range();
    settings_save_u8("rng", range_idx);
}

/* Settings panel: everything from tickets 03-06 that isn't the radar. */
static lv_obj_t *settings_panel, *gear_btn, *h12_btn_label, *sweep_btn_label;
static void settings_open_cb(lv_event_t *e)  { lv_obj_clear_flag(settings_panel, LV_OBJ_FLAG_HIDDEN); }
static void settings_close_cb(lv_event_t *e) { lv_obj_add_flag(settings_panel, LV_OBJ_FLAG_HIDDEN); }
static void h12_btn_cb(lv_event_t *e)
{
    local_time_tapped_cb(e);
    lv_label_set_text(h12_btn_label, clock_12h ? "12 h" : "24 h");
}

static void sweep_btn_cb(lv_event_t *e)           /* Settings: sweep on / off, remembered */
{
    sweep_on = !sweep_on;
    lv_label_set_text(sweep_btn_label, sweep_on ? "Sweep on" : "Sweep off");
    sweep_update_running();
    settings_save_u8("sweep", sweep_on);
}

/* A button with a text label, in a flex row or column. */
static lv_obj_t *button(lv_obj_t *parent, const char *t, int w, int h, lv_event_cb_t cb, lv_obj_t **label_out)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = text(b, t, FONT_PANE, lv_color_white());
    lv_obj_center(l);
    if (label_out) *label_out = l;
    return b;
}

/* --- Online or not --------------------------------------------------------------
 * An event group is a set of on/off flags tasks can wait on. NET_ONLINE is
 * set when Wi-Fi has an IP address and cleared when it drops; the adsb.fi
 * task sleeps until it is set.                                              */
static EventGroupHandle_t net_events;
#define NET_ONLINE BIT0

/* --- Wi-Fi ------------------------------------------------------------------
 * Network name and password come from the project settings
 * (SDK Configuration Editor > Plane Radar). They are saved in sdkconfig,
 * which Git ignores, so your password never reaches GitHub.                  */
static lv_obj_t *wifi_label;    /* "Wi-Fi: connecting..." or "IP 192.168.1.23" */
static char wifi_ssid[33], wifi_pass[64];               /* ticket 19: from NVS, not the code */

/* --- One queue into the screen ----------------------------------------------
 * Golden rule: only the LVGL task touches the screen. Other tasks (the Wi-Fi
 * event task, our counter task) put small messages in a queue instead. An LVGL
 * timer, running inside the LVGL task, empties the queue ten times a second.  */
typedef enum { MSG_UPTIME, MSG_WIFI, MSG_MEM, MSG_SETUP, MSG_CONFIG } ui_msg_kind_t;   /* ticket 19 */

typedef struct {
    ui_msg_kind_t kind;
    uint32_t      seconds;      /* MSG_UPTIME                     */
    char          text[48];     /* MSG_WIFI                       */
    lv_color_t    color;        /* MSG_WIFI                       */
    bool          big;          /* MSG_WIFI: 48 px (IP) or 24 px  */
    uint32_t      ram_kb;       /* MSG_MEM: free internal RAM     */
    uint32_t      psram_kb;     /* MSG_MEM: free PSRAM            */
} ui_msg_t;

static QueueHandle_t ui_queue;
static lv_obj_t *uptime_label;
static lv_obj_t *mem_label;
static TaskHandle_t uptime_handle;   /* kept so the memory report can ask about its stack */

/* Post Wi-Fi news. Safe from any task: it only copies a message into the queue. */
static void wifi_show(const char *text, lv_color_t color, bool big)
{
    ui_msg_t m = { .kind = MSG_WIFI, .color = color, .big = big };
    strlcpy(m.text, text, sizeof(m.text));
    if (xQueueSend(ui_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "UI queue full, dropped: %s", text);
    }
}

/* A second, independent task: counts seconds and posts them. It never waits
 * for the screen, and the screen never waits for it.                        */
/* Ticket 20: the uptime task is also the watchdogs' heartbeat. The task
 * watchdog watches it (10 s), and once a second it checks that the
 * network tasks are still beating (health.c).                        */
static void uptime_task(void *arg)
{
    uint32_t seconds = 0;
    esp_task_wdt_add(NULL);                  /* watched: if this loop stops, restart */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));     /* sleep politely; other tasks run */
        esp_task_wdt_reset();                /* "still here" */
        health_check();                      /* and the network tasks? */
        ui_msg_t m = { .kind = MSG_UPTIME, .seconds = ++seconds };
        xQueueSend(ui_queue, &m, 0);         /* 0 = never block if full        */
    }
}

/* --- Memory report -------------------------------------------------------------
 * Two kinds of RAM: fast internal (about 300 KB, needed by Wi-Fi and DMA) and
 * 8 MB PSRAM (screen pictures). "Lowest ever" is the number that matters: if it
 * creeps down hour after hour, something is leaking. Stack "left" is the least
 * free stack a task has ever had: near 0 means it is about to overflow.      */
static void memory_report(void)
{
    size_t ram   = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t ram_lo = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t ps    = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t ps_lo = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Memory: RAM %u KB free (lowest %u KB), PSRAM %u KB free (lowest %u KB)",
             (unsigned)(ram / 1024), (unsigned)(ram_lo / 1024), (unsigned)(ps / 1024), (unsigned)(ps_lo / 1024));
    ESP_LOGD(TAG, "Largest RAM block %u KB; uptime task stack left %u bytes",
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             uptime_handle ? (unsigned)uxTaskGetStackHighWaterMark(uptime_handle) : 0u);
    ui_msg_t m = { .kind = MSG_MEM, .ram_kb = ram / 1024, .psram_kb = ps / 1024 };
    xQueueSend(ui_queue, &m, 0);
}

static void memory_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(5000));          /* first report once things settle */
    for (;;) {
        memory_report();
        vTaskDelay(pdMS_TO_TICKS(30000));     /* then every 30 seconds          */
    }
}

/* --- Breaking things on purpose (Debug panel) ------------------------------------
 * Long-press your name to open it. Each "break" runs in its own small task with
 * a plain name, so the crash report points straight at it.                     */
static int *volatile crash_ptr = NULL;     /* volatile: the compiler can't "fix" it */

/* --- Updates over Wi-Fi: the trial (ticket 20) -------------------------------------
 * After an update the bootloader starts the new version "on trial"
 * (PENDING_VERIFY). It has 3 minutes to prove itself: reach Wi-Fi and run
 * a full minute with the screen and network tasks healthy (any watchdog
 * or crash restarts it). Then we tell the bootloader to keep it. If it
 * restarts before that, or can't get there in 3 minutes, the bootloader
 * goes back to the version before, by itself. A version flashed by USB
 * is never on trial.
 * OTA_TEST_BAD 1 makes a deliberately broken build, to watch that happen:
 * it crashes 20 s after starting, every time. Build it, install it from
 * the page, watch it go back. Then set it to 0 again!                    */
#define OTA_TEST_BAD 0
#define TRIAL_OK_S   60
#define TRIAL_MAX_S  180
static bool on_trial;
static char update_note[96];                   /* Settings: "Update to ... rolled back" */
static lv_obj_t *version_label;

static void ota_boot_check(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(run, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        on_trial = true;
        ESP_LOGW(TAG, "New version %s on trial: Wi-Fi and %d s healthy to keep it", esp_app_get_description()->version, TRIAL_OK_S);
    }
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();   /* an update that failed */
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK) {
        snprintf(update_note, sizeof(update_note), "Update to %.32s failed to start: rolled back", d.version);
        ESP_LOGW(TAG, "%s", update_note);
    }
}

static void ota_trial_cb(lv_timer_t *t)          /* LVGL timer, once a second, while on trial */
{
    int64_t up_s = esp_timer_get_time() / 1000000;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    static int64_t online_since;
    if (!online) online_since = 0;
    else if (online_since == 0) online_since = up_s;
    if (online_since && up_s - online_since >= TRIAL_OK_S) {
        esp_ota_mark_app_valid_cancel_rollback();  /* the bootloader keeps it from now on */
        on_trial = false;
        ESP_LOGI(TAG, "New version %s passed its trial: kept", esp_app_get_description()->version);
        lv_label_set_text_fmt(version_label, "Version %s", esp_app_get_description()->version);
        lv_timer_del(t);
    } else if (up_s >= TRIAL_MAX_S) {
        ESP_LOGE(TAG, "New version failed its trial (no Wi-Fi in %d s): going back", TRIAL_MAX_S);
        esp_ota_mark_app_invalid_rollback_and_reboot();   /* restarts into the old one */
    }
}

#if OTA_TEST_BAD
static void bad_build_task(void *arg)
{
    ESP_LOGE(TAG, "OTA_TEST_BAD: this build crashes in 20 s, on purpose");
    vTaskDelay(pdMS_TO_TICKS(20000));
    *crash_ptr = 42;                             /* as Debug > Crash: a NULL write */
}
#endif

static void crasher_task(void *arg)
{
    ESP_LOGW(TAG, "Crashing on purpose in 1 s: writing to a NULL pointer");
    vTaskDelay(pdMS_TO_TICKS(1000));
    *crash_ptr = 42;                       /* address 0: the CPU refuses -> panic  */
    vTaskDelete(NULL);                     /* never reached */
}

static void hog_task(void *arg)
{
    ESP_LOGW(TAG, "Hogging core 0 for 15 s without ever sleeping...");
    int64_t end = esp_timer_get_time() + 15 * 1000000;
    while (esp_timer_get_time() < end) {
        /* No vTaskDelay: the IDLE task on core 0 never gets a turn. Ticket 20:
         * after 10 s the task watchdog restarts the board (it used to only
         * report it), and Settings says why.                              */
    }
    ESP_LOGI(TAG, "Hog finished, core 0 is free again");
    vTaskDelete(NULL);
}

static lv_obj_t *debug_panel;

/* --- Crash reports (core dumps) --------------------------------------------------
 * When the board panics, ESP-IDF saves a snapshot of every task to the
 * "coredump" partition before rebooting. At the next start we read a short
 * summary and show it on screen; "idf.py coredump-info" gives the full story.  */
static char last_crash[96];
static lv_obj_t *crash_label;

static const char *cause_text(uint32_t cause)
{
    switch (cause) {                        /* Xtensa CPU exception codes */
    case 0:  return "IllegalInstruction";
    case 6:  return "IntegerDivideByZero";
    case 9:  return "LoadStoreAlignment";
    case 28: return "LoadProhibited (bad read)";
    case 29: return "StoreProhibited (bad write)";
    default: return "CPU exception";
    }
}

static void crash_report_check(void)
{
    if (esp_core_dump_image_check() != ESP_OK) {
        ESP_LOGI(TAG, "No crash report in flash");
        return;
    }
    esp_core_dump_summary_t *s = calloc(1, sizeof(*s));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
        snprintf(last_crash, sizeof(last_crash), "Last crash: '%s' %s", s->exc_task, cause_text(s->ex_info.exc_cause));
        ESP_LOGW(TAG, "%s at PC 0x%08" PRIx32 ". Full details: idf.py coredump-info", last_crash, s->exc_pc);
    } else {
        ESP_LOGW(TAG, "A crash report exists but could not be read");
    }
    free(s);
}

static void crash_label_tapped_cb(lv_event_t *e)   /* tap to clear the report */
{
    esp_err_t err = esp_core_dump_image_erase();
    ESP_LOGI(TAG, "Crash report cleared (%s)", esp_err_to_name(err));
    lv_obj_add_flag(crash_label, LV_OBJ_FLAG_HIDDEN);
    if (gear_btn) lv_obj_remove_local_style_prop(gear_btn, LV_STYLE_BG_COLOR, 0);  /* gear back to normal */
}

static void debug_crash_cb(lv_event_t *e) { xTaskCreate(crasher_task, "crasher", 3072, NULL, 5, NULL); }
static void debug_hang_cb(lv_event_t *e)  { xTaskCreatePinnedToCore(hog_task, "hog", 3072, NULL, 5, NULL, 0); }
static void debug_mem_cb(lv_event_t *e)   { memory_report(); }
static void debug_close_cb(lv_event_t *e) { lv_obj_add_flag(debug_panel, LV_OBJ_FLAG_HIDDEN); }

static void debug_button(lv_obj_t *parent, const char *text, lv_color_t color, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 520, 52);
    lv_obj_set_style_bg_color(btn, color, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = lv_label_create(btn);
    lv_label_set_text(t, text);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_24, 0);
    lv_obj_center(t);
}

static void build_debug_panel(void)
{
    debug_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(debug_panel, 580, 360);
    lv_obj_center(debug_panel);
    lv_obj_set_style_bg_color(debug_panel, lv_color_hex(0x1b2333), 0);
    lv_obj_set_flex_flow(debug_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(debug_panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = lv_label_create(debug_panel);
    lv_label_set_text(title, "Debug tools (watch the monitor)");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    debug_button(debug_panel, "Crash: NULL pointer",  lv_palette_main(LV_PALETTE_RED),   debug_crash_cb);
    debug_button(debug_panel, "Hang core 0 (restarts)", lv_palette_main(LV_PALETTE_AMBER), debug_hang_cb);
    debug_button(debug_panel, "Memory report now",    lv_palette_main(LV_PALETTE_BLUE),  debug_mem_cb);
    debug_button(debug_panel, "Close",                lv_palette_main(LV_PALETTE_GREY),  debug_close_cb);
    lv_obj_add_flag(debug_panel, LV_OBJ_FLAG_HIDDEN);
}

/* Runs inside the LVGL task every 100 ms (lock already held): apply messages. */
/* --- Wi-Fi setup (ticket 19) ------------------------------------------------------
 * No Wi-Fi saved: the radar makes its own network and shows how to join it,
 * with a QR code your phone's camera understands ("WIFI:T:WPA;S:...;P:...;;").
 * Shown on LVGL's top layer, above everything, until the board restarts.  */
static bool setup_mode;

static void setup_panel_show(void)
{
    lv_obj_t *p = lv_obj_create(lv_layer_top());
    lv_obj_set_size(p, 760, 440);
    lv_obj_center(p);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0b1220), 0);
    lv_obj_set_style_border_color(p, lv_palette_main(LV_PALETTE_GREEN), 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 16, 0);                     /* stage 4: known room inside */
    char join[96];
    snprintf(join, sizeof(join), "WIFI:T:WPA;S:%s;P:%s;;", portal_ssid(), portal_password());
    /* Stage 4: the code was 280 px with its border and ran under the text.
     * Now 220 px on a 244 px white card (cameras need a white margin),
     * on the left; the text starts 30 px to the right of the card.       */
    lv_obj_t *card = lv_obj_create(p);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 244, 244);
    lv_obj_set_style_bg_color(card, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 6, 0);
    lv_obj_align(card, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *qr = lv_qrcode_create(card, 220, lv_color_black(), lv_color_white());
    lv_qrcode_update(qr, join, strlen(join));
    lv_obj_center(qr);
    lv_obj_t *t = text(p, "", FONT_BIG, lv_color_white());
    lv_obj_set_width(t, 450);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_align(t, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_label_set_text_fmt(t, "Set up Wi-Fi from your phone\n\n"
                             "1. Scan the code with the camera,\n    or join Wi-Fi \"%s\",\n    password %s\n\n"
                             "2. The setup page opens by itself\n    (or go to http://192.168.4.1)\n\n"
                             "3. Choose your Wi-Fi, type its\n    password, tap Save",
                          portal_ssid(), portal_password());
}

/* --- The settings page (ticket 19) ------------------------------------------------
 * webconfig.c runs in the web server's task, so it must not touch the screen.
 * It reads the settings (plain numbers: safe to read from anywhere) and hands
 * back new ones; we keep a copy and post MSG_CONFIG, and the LVGL task applies
 * each change with the very same code the buttons use.                     */
static radar_config_t cfg_pending;

/* Site profiles: where a radar lives, its centre and its clock in one go.
 * The first radar is Birmingham's; Albany and Saratoga are its clones.   */
/* Ticket 20: and its nights. At home the screen dims 23:00-06:00; at the
 * club (Saratoga) nobody is watching at night: off 22:00-07:00.          */
typedef struct { const char *label; const char *code; uint8_t zone, night_from, night_to, night_off; } site_t;
static const site_t SITES[] = {
    { "Birmingham (EGBB, UK time; night dim 23-06)",      "EGBB", 0, 23, 6, 0 },
    { "Albany (KALB, US East; night dim 23-06)",          "KALB", 1, 23, 6, 0 },
    { "Saratoga County club (5B2, US East; off 22-07)",   "5B2",  1, 22, 7, 1 },
};
#define SITE_COUNT (sizeof(SITES) / sizeof(SITES[0]))
static portMUX_TYPE cfg_lock = portMUX_INITIALIZER_UNLOCKED;
static void config_apply(void);                     /* below, it needs the whole screen */

static void config_get(radar_config_t *c)
{
    memset(c, 0, sizeof(*c));
    const airport_t *ce = centre, *wa = watched;       /* one read each */
    if (ce) strlcpy(c->centre, ce->code, sizeof(c->centre));
    if (wa) strlcpy(c->watched, wa->code, sizeof(c->watched));
    c->linked = linked;
    c->range_nm = RANGES_NM[range_idx < RANGE_COUNT ? range_idx : 3];
    c->brightness = brightness;
    c->night_from = night_from;  c->night_to = night_to;  c->night_pct = night_pct;
    c->night_off = night_off;
    c->source = source;
    c->zone = zone_idx;
    c->h12 = clock_12h;
    c->sweep = sweep_on;
    c->ogn_unnamed = ogn_unnamed;
    strlcpy(c->wifi, wifi_ssid, sizeof(c->wifi));
    c->home_set = home_set;
    c->home_lat = home_place.lat;
    c->home_lon = home_place.lon;
}

static void config_set(const radar_config_t *c)
{
    portENTER_CRITICAL(&cfg_lock);
    cfg_pending = *c;
    portEXIT_CRITICAL(&cfg_lock);
    ui_msg_t m = { .kind = MSG_CONFIG };
    xQueueSend(ui_queue, &m, pdMS_TO_TICKS(100));
}

/* Ticket 20: the screen's own watchdog entry. The LVGL task can't be added
 * to the task watchdog directly (the adapter owns it), so it is a "user":
 * this LVGL timer feeds it once a second. If the screen task hangs, the
 * timer stops, and 10 s later the board restarts instead of freezing.  */
static esp_task_wdt_user_handle_t screen_wdt;
static void screen_wdt_cb(lv_timer_t *t)
{
    if (screen_wdt == NULL) esp_task_wdt_add_user("screen", &screen_wdt);   /* first time: join */
    else esp_task_wdt_reset_user(screen_wdt);
}

static void ui_queue_timer_cb(lv_timer_t *t)
{
    ui_msg_t m;
    while (xQueueReceive(ui_queue, &m, 0) == pdTRUE) {
        if (m.kind == MSG_SETUP) {                 /* ticket 19: no Wi-Fi saved */
            setup_panel_show();
            continue;
        }
        if (m.kind == MSG_CONFIG) {                /* ticket 19: the settings page */
            config_apply();
            continue;
        }
        if (m.kind == MSG_UPTIME) {
            lv_label_set_text_fmt(uptime_label, "Uptime %" PRIu32 " s", m.seconds);
        } else if (m.kind == MSG_MEM) {
            lv_label_set_text_fmt(mem_label, "RAM %" PRIu32 " KB  PSRAM %" PRIu32 " KB", m.ram_kb, m.psram_kb);
        } else {
            lv_label_set_text(wifi_label, m.text);
            lv_obj_set_style_text_color(wifi_label, m.color, 0);
            lv_obj_set_style_text_font(wifi_label, m.big ? &lv_font_montserrat_48 : &lv_font_montserrat_24, 0);
        }
    }
}

/* --- Reconnecting politely ---------------------------------------------------
 * After a drop we wait 1 s, then 2, 4, 8, 16, then 30 s between tries, so a
 * router reboot does not get hammered. A one-shot esp_timer does the waiting:
 * the event handler must never sleep, or every other event queues up.       */
static esp_timer_handle_t retry_timer;
static uint32_t retry_count;

static void retry_timer_cb(void *arg)
{
    ESP_LOGI(TAG, "Wi-Fi retry #%" PRIu32, retry_count);
    esp_wifi_connect();
}

static uint32_t backoff_seconds(uint32_t attempt)
{
    uint32_t s = 1u << (attempt < 5 ? attempt : 5);   /* 1, 2, 4, 8, 16, 32 */
    return s > 30 ? 30 : s;
}

/* Turn the most common disconnect codes into words. */
static const char *reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:             return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:       return "wrong password?";
    case WIFI_REASON_BEACON_TIMEOUT:          return "signal lost";
    case WIFI_REASON_ASSOC_LEAVE:             return "disconnected";
    case WIFI_REASON_CONNECTION_FAIL:         return "connection failed";
    default:                                  return "see log";
    }
}

/* --- A name on the network (ticket 19, stage 3) -----------------------------------
 * mDNS ("multicast DNS") lets phones and PCs on the same Wi-Fi find the radar
 * as planeradar.local, with no router settings: they ask the whole network
 * "who is planeradar.local?" and the radar answers with its address.
 * Announcing "_http._tcp" also lists it in network browsers.              */
static void mdns_announce(void)
{
    static bool started;
    if (started) return;                               /* Wi-Fi came back: already running */
    if (mdns_init() != ESP_OK) { ESP_LOGW(TAG, "mDNS didn't start: use the IP address"); return; }
    started = true;
    mdns_hostname_set("planeradar");
    mdns_instance_name_set("Plane Radar");
    mdns_service_add("Plane Radar settings", "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "Settings page also at http://planeradar.local/");
}

/* ESP-IDF calls this for every Wi-Fi and IP event: our "event loop" callback. */

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (setup_mode) return;                                /* setup: the portal is in charge */
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Wi-Fi started, connecting to \"%s\"", wifi_ssid);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "Wi-Fi joined, waiting for an IP address");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(net_events, NET_ONLINE);      /* adsb.fi task: pause */
        uint32_t wait = backoff_seconds(retry_count++);
        char text[48];
        snprintf(text, sizeof(text), "Wi-Fi: %s, retry in %" PRIu32 " s", reason_text(d->reason), wait);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d: %s), retry #%" PRIu32 " in %" PRIu32 " s",
                 d->reason, reason_text(d->reason), retry_count, wait);
        wifi_show(text, lv_palette_main(LV_PALETTE_AMBER), false);
        esp_timer_stop(retry_timer);                       /* harmless if not running */
        esp_timer_start_once(retry_timer, (uint64_t)wait * 1000000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        char text[48];
        snprintf(text, sizeof(text), "Page: planeradar.local or " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "Online: %s (after %" PRIu32 " retries)", text, retry_count);
        retry_count = 0;                                   /* next drop starts at 1 s again */
        xEventGroupSetBits(net_events, NET_ONLINE);        /* adsb.fi task: go */
        wifi_show(text, lv_palette_main(LV_PALETTE_GREY), false);   /* the clock is the star now */
        static const char *zone_names[ZONE_COUNT], *site_names[SITE_COUNT];
        for (size_t i = 0; i < ZONE_COUNT; i++) zone_names[i] = ZONES[i].label;
        for (size_t i = 0; i < SITE_COUNT; i++) site_names[i] = SITES[i].label;
        const webconfig_t web = { .get = config_get, .set = config_set,
                                  .zone_names = zone_names, .zones = ZONE_COUNT,
                                  .ranges = RANGES_NM, .nranges = RANGE_COUNT,
                                  .site_names = site_names, .sites = SITE_COUNT,
                                  .find = find_place };
        webconfig_start(&web);                             /* ticket 19: once; later calls do nothing */
        mdns_announce();                                   /* stage 3: http://planeradar.local */
        mirror_start();                                    /* ticket 21: /data.json on the same server */
    }
}

static void wifi_start(void)
{
    /* Ticket 19: the Wi-Fi comes from NVS. The very first time, a Wi-Fi
     * built in the old way (sdkconfig.secrets, lesson 04) is copied over, so
     * nothing needs setting up again; after that, the code's copy is unused. */
    bool have = wifi_creds_load(wifi_ssid, sizeof(wifi_ssid), wifi_pass, sizeof(wifi_pass));
    if (!have && !wifi_creds_ever_saved() && strlen(CONFIG_RADAR_WIFI_SSID) > 0) {
        strlcpy(wifi_ssid, CONFIG_RADAR_WIFI_SSID, sizeof(wifi_ssid));
        strlcpy(wifi_pass, CONFIG_RADAR_WIFI_PASSWORD, sizeof(wifi_pass));
        wifi_creds_save(wifi_ssid, wifi_pass);
        have = true;
    }
    setup_mode = !have;
    const esp_timer_create_args_t targs = { .callback = retry_timer_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer));

    ESP_ERROR_CHECK(esp_netif_init());                 /* the TCP/IP stack        */

    /* Network time (SNTP): ask pool.ntp.org as soon as Wi-Fi is up, then
     * re-check every hour. Until the first answer the clock shows dashes.  */
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.sync_cb = time_synced_cb;
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));
    ESP_ERROR_CHECK(esp_event_loop_create_default());  /* where events are posted */
    esp_netif_create_default_wifi_sta();               /* "station" = a client    */

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        wifi_event_handler, NULL, NULL));

    if (setup_mode) {                                  /* nothing saved: set up from a phone */
        portal_start();
        ui_msg_t m = { .kind = MSG_SETUP };
        xQueueSend(ui_queue, &m, 0);
        wifi_show("Wi-Fi: setup mode", lv_palette_main(LV_PALETTE_AMBER), false);
        return;
    }

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, wifi_ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, wifi_pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = strlen(wifi_pass) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;            /* also works with WPA3 routers */

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());                 /* -> WIFI_EVENT_STA_START */
    wifi_show("Wi-Fi: connecting...", lv_palette_main(LV_PALETTE_GREY), false);
}

/* Build the screen. Runs once, with the LVGL lock held. */
/* --- Flight list -----------------------------------------------------------------
 * One row per aircraft: callsign, altitude, climb arrow, distance. All rows
 * share two styles (style_row, style_cell): change a style once and every row
 * follows, like a shared display attribute.                                  */
static lv_style_t style_row, style_cell;
static lv_obj_t *list_rows, *count_label;
static lv_obj_t *tab_flights, *tab_moves, *flights_view, *moves_view;   /* ticket 15 */
static lv_obj_t *tab_wx, *wx_view;                                     /* ticket 23 */
static lv_obj_t *d_call, *d_reg, *d_alt, *d_speed, *d_route, *d_where, *d_hint;   /* detail pane lines */
static lv_obj_t *d_desc, *d_from, *d_to;         /* page 2: full type, from, to */
static bool detail_page2;                        /* tap the pane to switch pages */

static void list_styles_init(void)
{
    lv_style_init(&style_row);
    lv_style_set_height(&style_row, 32);              /* 20 px text in a 32 px row */
    lv_style_set_pad_column(&style_row, 4);
    lv_style_set_radius(&style_row, 4);
    lv_style_set_bg_color(&style_row, lv_palette_darken(LV_PALETTE_BLUE, 3));
    lv_style_set_bg_opa(&style_row, LV_OPA_TRANSP);   /* invisible until selected... */
    lv_style_init(&style_cell);
    lv_style_set_text_font(&style_cell, FONT_PANE);
    lv_style_set_text_color(&style_cell, lv_color_white());
}

/* One column of a row: fixed width, so the columns line up like a table. */
static lv_obj_t *cell(lv_obj_t *row, const char *t, int w, lv_text_align_t align, lv_color_t color)
{
    lv_obj_t *c = lv_label_create(row);
    lv_obj_add_style(c, &style_cell, 0);
    lv_label_set_long_mode(c, LV_LABEL_LONG_CLIP);
    lv_label_set_text(c, t);
    lv_obj_set_width(c, w);
    lv_obj_set_style_text_align(c, align, 0);
    lv_obj_set_style_text_color(c, color, 0);
    return c;
}

/* A row container: no background, columns side by side, centred vertically. */
static lv_obj_t *list_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_add_style(row, &style_row, 0);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

/* --- Movements tab (ticket 15) ----------------------------------------------------
 * The adsb task runs the state machine (movements.c) and sends the board
 * with every batch; this only shows it. Arriving on top (soonest first),
 * then the last 8 events, newest first, two lines each.                   */
static mv_arriving_t mv_arr[MV_ARRIVING_MAX];
static mv_event_t mv_ev[MV_LOG_MAX];
static mv_departing_t mv_dep[MV_DEPARTING_MAX];              /* stage 4 */
static size_t mv_dep_n;
static size_t mv_arr_n, mv_ev_n;
static bool mv_live, mv_clock;            /* live data yet? network clock set? */

static lv_obj_t *moves_text(lv_obj_t *parent, const char *t, lv_color_t color)
{
    lv_obj_t *l = text(parent, t, FONT_PANE, color);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);     /* too long: ends in "..." */
    return l;
}

/* Stage 4: where is this aircraft in traffic[] (the 30 shown)? -1 = not there. */
static int traffic_index_of(const char *hex)
{
    for (size_t i = 0; i < traffic_n; i++) {
        if (strcmp(traffic[i].hex, hex) == 0) return (int)i;
    }
    return -1;
}

static void select_aircraft(int idx);                       /* with the flight list, below */

/* An Arriving or Departing row was tapped: select that aircraft, just like
 * a row in Flights. The row carries the aircraft's hex address (a pointer
 * into mv_arr / mv_dep, which stay put until the next batch redraws them). */
static void moves_row_clicked_cb(lv_event_t *e)
{
    int idx = traffic_index_of((const char *)lv_event_get_user_data(e));
    if (idx >= 0) select_aircraft(idx);                     /* highlight on the radar + details */
}

/* Make a Movements row tappable if its aircraft is on the radar; blue if selected. */
static bool moves_row_tappable(lv_obj_t *row, const char *hex)
{
    int idx = traffic_index_of(hex);
    if (idx < 0) return false;
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, moves_row_clicked_cb, LV_EVENT_CLICKED, (void *)hex);
    if (idx == selected) lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    return true;
}

static void moves_show(void)
{
    if (moves_view == NULL || lv_obj_has_flag(moves_view, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_clean(moves_view);
    lv_color_t grey = lv_palette_main(LV_PALETTE_GREY), blue = lv_palette_main(LV_PALETTE_LIGHT_BLUE);
    if (!mv_live)  { moves_text(moves_view, "Live data only", grey);               return; }
    if (!mv_clock) { moves_text(moves_view, "Waiting for the network clock", grey); return; }

    char head[48];                                          /* ticket 18: which airport */
    if (watched && watched != centre) snprintf(head, sizeof(head), "At %s (radar: %s)%s", watched->code, centre->code, linked ? "" : ", held");
    else snprintf(head, sizeof(head), "At %s", watched ? watched->code : "?");
    moves_text(moves_view, head, blue);
    moves_text(moves_view, "Arriving", grey);
    if (mv_arr_n == 0) moves_text(moves_view, "  none right now", grey);
    for (size_t i = 0; i < mv_arr_n; i++) {
        const mv_arriving_t *r = &mv_arr[i];
        lv_obj_t *row = list_row(moves_view);
        char what[16], eta[24];
        if (r->likely)        snprintf(what, sizeof(what), "Likely");
        else                  snprintf(what, sizeof(what), "from %s", r->from);
        if (r->eta_min < 0)   snprintf(eta, sizeof(eta), "-");
        else if (r->eta_min < 1) snprintf(eta, sizeof(eta), "now");
        else                  snprintf(eta, sizeof(eta), "%d min", r->eta_min);   /* an estimate */
        bool on_radar = moves_row_tappable(row, r->hex);      /* stage 4: tap it, if it's on the radar */
        cell(row, r->callsign, 104, LV_TEXT_ALIGN_LEFT,
             on_radar ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY));   /* grey: not among the 30 shown */
        cell(row, what, 112, LV_TEXT_ALIGN_LEFT, r->likely ? lv_palette_main(LV_PALETTE_AMBER) : blue);
        cell(row, eta, 64, LV_TEXT_ALIGN_RIGHT, grey);
    }

    moves_text(moves_view, "Departing", grey);              /* stage 4: up to 3, until 25 nm out */
    if (mv_dep_n == 0) moves_text(moves_view, "  none right now", grey);
    for (size_t i = 0; i < mv_dep_n; i++) {
        const mv_departing_t *r = &mv_dep[i];
        lv_obj_t *row = list_row(moves_view);
        char where[16], dist[16];
        snprintf(where, sizeof(where), r->to[0] ? "to %s" : "", r->to);
        snprintf(dist, sizeof(dist), "%.0f nm", r->dist_nm);
        bool on_radar = moves_row_tappable(row, r->hex);
        cell(row, r->callsign, 104, LV_TEXT_ALIGN_LEFT, on_radar ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY));
        cell(row, where, 112, LV_TEXT_ALIGN_LEFT, lv_palette_main(LV_PALETTE_CYAN));
        cell(row, dist, 64, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    }

    moves_text(moves_view, "Movements", grey);
    if (mv_ev_n == 0) moves_text(moves_view, "  none yet", grey);
    for (size_t i = 0; i < mv_ev_n; i++) {
        const mv_event_t *e = &mv_ev[i];
        struct tm z, l;
        gmtime_r(&e->when, &z);
        localtime_r(&e->when, &l);
        char line[96];
        snprintf(line, sizeof(line), "%02d:%02dZ %02d:%02d %s%s %s", z.tm_hour, z.tm_min, l.tm_hour, l.tm_min,
                 e->arrival ? "ARR" : "DEP", e->inferred ? "~" : "", e->callsign);
        moves_text(moves_view, line, e->arrival ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_CYAN));
        bool elsewhere = watched && strcmp(e->field, watched->code) != 0;   /* logged at another airport */
        snprintf(line, sizeof(line), "  %s %s%s%s%s%s", e->tail, e->type,
                 e->other_end[0] ? (e->arrival ? " from " : " to ") : "", e->other_end,
                 elsewhere ? " at " : "", elsewhere ? e->field : "");
        moves_text(moves_view, line, grey);
    }
}

/* Tabs: Flights (the list), Movements, or Wx (ticket 23: the weather). */
typedef enum { TAB_FLIGHTS, TAB_MOVES, TAB_WX } tab_id_t;
static void wx_show(void);                                  /* ticket 23: below, with the weather */
static void wx_chip_show(void);
static void wx_radar_update(void);                          /* stage 3 */

static void tabs_show(tab_id_t t)
{
    lv_obj_t *tabs[] = { tab_flights, tab_moves, tab_wx }, *views[] = { flights_view, moves_view, wx_view };
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_bg_opa(tabs[i], i == (int)t ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (i == (int)t) lv_obj_clear_flag(views[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(views[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (t == TAB_MOVES) moves_show();
    if (t == TAB_WX) wx_show();
}
static void tab_flights_cb(lv_event_t *e) { tabs_show(TAB_FLIGHTS); }
static void tab_moves_cb(lv_event_t *e)   { tabs_show(TAB_MOVES); }
static void tab_wx_cb(lv_event_t *e)      { tabs_show(TAB_WX); }

/* Hold the Movements tab: unlink (keep watching this airport) or link again. */
static void tab_moves_held_cb(lv_event_t *e)
{
    linked = !linked;
    settings_save_u8("lnk", linked);
    if (linked) watched_set(centre);
    ESP_LOGI(TAG, "Movements %s: watching %s", linked ? "linked to the radar" : "held", watched->code);
    tabs_show(TAB_MOVES);
}

static lv_obj_t *tab(lv_obj_t *parent, const char *t, int x, int w, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, 32);                                  /* ticket 23: three tabs, three widths */
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_bg_color(b, lv_palette_darken(LV_PALETTE_BLUE, 3), 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = text(b, t, FONT_PANE, lv_color_white());
    lv_obj_center(l);
    return b;
}

/* Ticket 14: what do we know about this flight's route? Honest by design:
 * ROUTE_KNOWN only when hexdb.io has a route AND it fits where the aircraft
 * actually is (route_fits). Demo and privacy-blocked aircraft are never
 * looked up.                                                              */
typedef enum { ROUTE_UNKNOWN, ROUTE_ASKING, ROUTE_KNOWN } route_state_t;

static route_state_t route_state(const aircraft_t *a, route_t *r)
{
    if (fix_us == 0 || a->blocked || !route_callsign_ok(a->callsign)) return ROUTE_UNKNOWN;
    if (!routes_get(a->callsign, r)) return ROUTE_ASKING;
    return route_fits(r, a->lat, a->lon) ? ROUTE_KNOWN : ROUTE_UNKNOWN;
}

static void show_lines(lv_obj_t **lines, size_t n, bool on)
{
    for (size_t i = 0; i < n; i++) {
        if (on) lv_obj_clear_flag(lines[i], LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(lines[i], LV_OBJ_FLAG_HIDDEN);
    }
}

/* Fill the detail pane from the selected aircraft. Two pages: the numbers
 * (page 1), or the full type and where it's flying from and to (page 2). */
static void full_page_fill(void);                  /* stage 3: below */

static void detail_show(void)
{
    bool none = selected < 0 || (size_t)selected >= traffic_n;
    if (none) full_page_fill();                        /* stage 3: closes it */
    lv_obj_t *page1[] = { d_reg, d_alt, d_speed, d_route, d_where };
    lv_obj_t *page2[] = { d_desc, d_from, d_to };
    show_lines(&d_call, 1, !none);
    show_lines(page1, sizeof(page1) / sizeof(page1[0]), !none && !detail_page2);
    show_lines(page2, sizeof(page2) / sizeof(page2[0]), !none && detail_page2);
    show_lines(&d_hint, 1, none);
    if (none) return;

    const aircraft_t *a = &traffic[selected];
    if (detail_page2) {
        route_t r;
        lv_label_set_text(d_call, a->callsign);
        lv_label_set_text(d_desc, a->desc[0] ? a->desc : a->type);   /* "BOEING 737-800" */
        switch (route_state(a, &r)) {
        case ROUTE_KNOWN:
            lv_label_set_text(d_from, r.from.name[0] ? r.from.name : r.from.icao);
            lv_label_set_text_fmt(d_to, LV_SYMBOL_RIGHT " %s", r.to.name[0] ? r.to.name : r.to.icao);
            break;
        case ROUTE_ASKING:
            lv_label_set_text(d_from, "Route");
            lv_label_set_text(d_to, "looking up");
            break;
        default:                           /* the spec's words, over two lines */
            lv_label_set_text(d_from, "Route");
            lv_label_set_text(d_to, "unknown");
            break;
        }
        return;
    }
    char alt[12];
    traffic_format_altitude(a, alt, sizeof(alt));
    lv_label_set_text(d_call, a->callsign);
    lv_label_set_text_fmt(d_reg, "%s %s", a->reg, a->type);
    if (a->on_ground) lv_label_set_text(d_alt, alt);
    else              lv_label_set_text_fmt(d_alt, "%s %+d", alt, a->vrate_fpm);   /* e.g. 4,500 +1800 */
    lv_label_set_text_fmt(d_speed, "GS %u kt", a->gs_kt);
    route_t r;
    switch (route_state(a, &r)) {          /* "Route unknown" is 164 px: too wide here */
    case ROUTE_KNOWN:                      /* "BHX - AGP": airport codes passengers know */
        lv_label_set_text_fmt(d_route, "%s - %s", r.from.iata[0] ? r.from.iata : r.from.icao,
                              r.to.iata[0] ? r.to.iata : r.to.icao);
        break;
    case ROUTE_ASKING:  lv_label_set_text(d_route, "Route ...");  break;
    default:            lv_label_set_text(d_route, "Route ?");    break;
    }
    /* LVGL's own printf (lv_label_set_text_fmt) has no decimals: "%.1f" printed
     * "f", and anything after it read the wrong argument (it crashed the full
     * page). The C library's snprintf has them: write the text, then set it. */
    char where[32];
    snprintf(where, sizeof(where), "%.1f nm %03u", a->dist_nm, a->bearing_deg);   /* distance, bearing */
    lv_label_set_text(d_where, where);
    full_page_fill();                                        /* stage 3: if it's open, it keeps up */
}

/* Select an aircraft by index (from the radar or the list): highlight its row,
 * scroll the list to it, highlight its blip, show its details. Same again
 * deselects. One function, two ways in: radar and list always agree.        */
static void select_aircraft(int idx)
{
    selected = (idx == selected) ? -1 : idx;
    uint32_t n = lv_obj_get_child_cnt(list_rows);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_set_style_bg_opa(lv_obj_get_child(list_rows, i), (int)i == selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    if (selected >= 0 && (uint32_t)selected < n) {
        lv_obj_scroll_to_view(lv_obj_get_child(list_rows, selected), LV_ANIM_ON);
    }
    blips_highlight();
    if (selected >= 0 && fix_us != 0 && !traffic[selected].blocked) {
        routes_want(traffic[selected].callsign, true);   /* tapped: look it up next */
    }
    ESP_LOGI(TAG, "Selected: %s", selected >= 0 ? traffic[selected].callsign : "none");
    detail_show();
    moves_show();                                            /* stage 4: the Arriving row too */
}

/* The detail pane was tapped: the other page. */
/* --- The full page (ticket 21, stage 3) ---------------------------------------------
 * Tap the detail pane: everything about the selected aircraft, the whole
 * screen, big. It keeps up as new data comes. Tap anywhere to go back.  */
static lv_obj_t *full_page, *fp_call, *fp_airline, *fp_type, *fp_route, *fp_lines[5];

static void full_page_close_cb(lv_event_t *e) { lv_obj_add_flag(full_page, LV_OBJ_FLAG_HIDDEN); }

static void full_page_create(void)
{
    full_page = lv_obj_create(lv_scr_act());             /* made last: on top of the screen */
    lv_obj_remove_style_all(full_page);
    lv_obj_set_size(full_page, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    lv_obj_set_style_bg_color(full_page, C_PANE, 0);
    lv_obj_set_style_bg_opa(full_page, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(full_page, 24, 0);
    lv_obj_set_style_pad_row(full_page, 6, 0);
    lv_obj_set_flex_flow(full_page, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(full_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(full_page, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(full_page, full_page_close_cb, LV_EVENT_CLICKED, NULL);
    fp_call    = text(full_page, "", &lv_font_montserrat_48, lv_color_white());
    fp_airline = text(full_page, "", FONT_BIG, lv_color_white());
    fp_type    = text(full_page, "", FONT_BIG, lv_palette_main(LV_PALETTE_GREY));
    fp_route   = text(full_page, "", FONT_BIG, lv_palette_main(LV_PALETTE_LIGHT_BLUE));
    for (int i = 0; i < 5; i++) fp_lines[i] = text(full_page, "", FONT_BIG, lv_color_white());
    lv_obj_t *hint = text(full_page, "Tap anywhere to go back", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_set_style_pad_top(hint, 10, 0);
    lv_obj_set_width(fp_route, LV_PCT(100));
    lv_label_set_long_mode(fp_route, LV_LABEL_LONG_DOT);     /* long airport names: "..." */
}


/* Fill it from the selected aircraft (if it's open); close it if there's none. */
static void full_page_fill(void)
{
    if (full_page == NULL || lv_obj_has_flag(full_page, LV_OBJ_FLAG_HIDDEN)) return;
    if (selected < 0 || (size_t)selected >= traffic_n) { lv_obj_add_flag(full_page, LV_OBJ_FLAG_HIDDEN); return; }
    const aircraft_t *a = &traffic[selected];
    lv_label_set_text(fp_call, a->callsign[0] ? a->callsign : a->hex);
    lv_obj_set_style_text_color(fp_call, altitude_color(a), 0);
    airline_t al;
    if (!a->blocked && routes_airline(a->callsign, &al))
        lv_label_set_text_fmt(fp_airline, "%s   (radio: \"%s\")", al.name, al.radio);
    else
        lv_label_set_text(fp_airline, a->source == AC_SOURCE_OGN ? "Glider network (OGN)" : "");
    lv_label_set_text_fmt(fp_type, "%s   %s%s%s%s", a->blocked ? "Blocked" : a->reg, a->desc[0] ? a->desc : a->type,
                          a->desc[0] && a->type[0] ? " (" : "", a->desc[0] ? a->type : "", a->desc[0] && a->type[0] ? ")" : "");
    route_t r;
    switch (route_state(a, &r)) {
    case ROUTE_KNOWN:
        lv_label_set_text_fmt(fp_route, "%s (%s)  " LV_SYMBOL_RIGHT "  %s (%s)",
                              r.from.name[0] ? r.from.name : r.from.icao, r.from.iata[0] ? r.from.iata : r.from.icao,
                              r.to.name[0] ? r.to.name : r.to.icao, r.to.iata[0] ? r.to.iata : r.to.icao);
        break;
    case ROUTE_ASKING: lv_label_set_text(fp_route, "Route: looking it up");  break;
    default:           lv_label_set_text(fp_route, "Route unknown");          break;
    }
    char alt[12];
    traffic_format_altitude(a, alt, sizeof(alt));
    bool fl = alt[0] == 'F' || alt[0] == 'G';                /* FL350 and GND have no "ft" */
    int climb = traffic_climb_sign(a);
    lv_label_set_text_fmt(fp_lines[0], "Altitude  %s%s%s", alt, fl ? "" : " ft",
                          climb > 0 ? "   climbing" : climb < 0 ? "   descending" : a->on_ground ? "" : "   level");
    if (a->vrate_fpm && !a->on_ground) lv_label_set_text_fmt(fp_lines[1], "Vertical speed  %+d ft/min", a->vrate_fpm);
    else                               lv_label_set_text(fp_lines[1], "Vertical speed  -");
    lv_label_set_text_fmt(fp_lines[2], "Ground speed  %u kt     Track  %03u" "\xC2\xB0", a->gs_kt, a->track_deg);
    char line[96];                                       /* decimals: snprintf, not LVGL's printf */
    snprintf(line, sizeof(line), "%.1f nm from %s, bearing %03u" "\xC2\xB0", a->dist_nm, centre->code, a->bearing_deg);
    lv_label_set_text(fp_lines[3], line);
    snprintf(line, sizeof(line), "Squawk %s     %s, position %.0f s old", a->squawk[0] ? a->squawk : "-",
             a->source == AC_SOURCE_OGN ? "OGN" : "ADS-B", a->pos_age_s);
    lv_label_set_text(fp_lines[4], line);
}

/* The detail pane was tapped (ticket 21, stage 3): the full page. */
static void detail_tapped_cb(lv_event_t *e)
{
    if (selected < 0) return;
    lv_obj_clear_flag(full_page, LV_OBJ_FLAG_HIDDEN);
    full_page_fill();
}

/* A row was tapped. */
static void row_clicked_cb(lv_event_t *e)
{
    select_aircraft((int)(intptr_t)lv_event_get_user_data(e));
}

/* (Re)draw every row from the traffic table. */
static void list_show(void)
{
    lv_coord_t scroll_y = lv_obj_get_scroll_y(list_rows);   /* keep your place in the list */
    lv_obj_clean(list_rows);                           /* delete the old rows */
    for (size_t i = 0; i < traffic_n; i++) {
        const aircraft_t *a = &traffic[i];
        char alt[12], dist[12];
        traffic_format_altitude(a, alt, sizeof(alt));
        if (a->dist_nm < 100)       snprintf(dist, sizeof(dist), "%.1f", a->dist_nm);
        else if (a->dist_nm < 1000) snprintf(dist, sizeof(dist), "%.0f", a->dist_nm);
        else                        snprintf(dist, sizeof(dist), "999+");   /* e.g. EGBB traffic seen from Albany */
        int climb = traffic_climb_sign(a);

        lv_obj_t *row = list_row(list_rows);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);   /* remember which */
        if ((int)i == selected) lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        cell(row, a->callsign, 104, LV_TEXT_ALIGN_LEFT, lv_color_white());
        cell(row, alt, 76, LV_TEXT_ALIGN_RIGHT,
             a->on_ground ? lv_palette_main(LV_PALETTE_GREY) : lv_color_white());
        cell(row, climb > 0 ? LV_SYMBOL_UP : climb < 0 ? LV_SYMBOL_DOWN : "", 24, LV_TEXT_ALIGN_CENTER,
             climb > 0 ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_AMBER));
        cell(row, dist, 56, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    }
    lv_obj_update_layout(list_rows);
    lv_obj_scroll_to_y(list_rows, scroll_y, LV_ANIM_OFF);
}

/* --- Airport picker ----------------------------------------------------------------
 * Tap the code in the radar's top-left corner. Pick a preset; the airport's
 * NAME is shown first, so a slip of the finger changes nothing until you tap
 * Switch. Then the radar, list and detail all re-centre on it.             */
static lv_obj_t *picker, *pick_confirm_row, *pick_name, *centre_chip_label;
static lv_obj_t *centre_chip;                               /* ticket 23: its edge shows VFR, IFR... */
static lv_obj_t *pick_presets, *pick_type_row, *pick_ta, *pick_msg, *pick_kb;
static const airport_t *pick_pending;              /* chosen, not yet confirmed */
#define RECENT_MAX 4
static const airport_t *recent[RECENT_MAX];         /* newest first; saved as "rec" (ticket 18) */
static lv_obj_t *pick_recent_row, *pick_recent;

/* Put 'a' at the front of the Recent list, without duplicates. */
static void recent_add(const airport_t *a)
{
    size_t i = 0;
    while (i < RECENT_MAX - 1 && recent[i] != NULL && recent[i] != a) i++;   /* where 'a' was, or the end */
    for (; i > 0; i--) recent[i] = recent[i - 1];                            /* shuffle the others down */
    recent[0] = a;
}

static void pick_chip(lv_obj_t *parent, const airport_t *a);  /* declared: defined below */

static void recent_show(void)
{
    lv_obj_clean(pick_recent);
    size_t n = 0;
    for (size_t i = 0; i < RECENT_MAX && recent[i]; i++, n++) pick_chip(pick_recent, recent[i]);
    if (n) lv_obj_clear_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
    else   lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
}

/* Move the whole radar to a new centre. */
/* The airport the Movements board watches (ticket 18). Normally the radar's
 * centre ("linked"); hold the Movements tab to keep watching this one while
 * the radar moves elsewhere. The log is kept, each event tagged.         */
static void moves_show(void);

static void watched_set(const airport_t *a)
{
    if (a == watched) return;
    watched = a;
    adsb_watch(a);                                          /* the board starts afresh; the log stays */
    settings_save_str("wch", a->code);
    moves_show();
}

/* Recent as text, "KALB,5B2,EGNX", for NVS. */
static void recent_save(void)
{
    char text[sizeof(saved_recent)] = "";
    for (size_t i = 0; i < RECENT_MAX && recent[i]; i++) {
        if (i) strlcat(text, ",", sizeof(text));
        strlcat(text, recent[i]->code, sizeof(text));
    }
    settings_save_str("rec", text);
}

static void centre_set(const airport_t *a)
{
    if (centre && centre != a) recent_add(centre);         /* where we were goes to Recent */
    centre = a;
    settings_save_str("ctr", a->code);                      /* ticket 18: remembered */
    recent_save();
    traffic_compute_geometry(traffic, traffic_n, a->lat, a->lon);   /* new distances */
    traffic_sort(traffic, traffic_n);
    selected = -1;
    radar_draw_background();
    blips_place();
    blips_highlight();
    list_show();
    detail_show();
    lv_label_set_text(centre_chip_label, a->code);
    if (rwy_obj) lv_obj_invalidate(rwy_obj);                 /* stage 4: this airport's runways */
    ogn_watch(a);                                            /* ticket 18: gliders follow the radar */
    weather_watch(a);                                        /* ticket 23: and the weather */
    adsb_runways_at(a);                                      /* ticket 24: and the runway in use */
    use_radar_update();                                      /* nothing known here yet */
    wx_chip_show();                                          /* its colour, when it comes */
    wx_radar_update();                                       /* stage 3: no arrow until then */
    wx_show();
    if (linked) watched_set(a);                              /* Movements follows too, unless unlinked */
    adsb_refresh_now();                                      /* fetch the new area straight away */
    ESP_LOGI(TAG, "Centre: %s, %s (%.4f, %.4f)", a->code, a->name, a->lat, a->lon);
}

/* Show "Name, CODE" and the Switch button: one tap to confirm. */
static void pick_offer(const airport_t *a)
{
    pick_pending = a;
    lv_label_set_text_fmt(pick_name, "%s, %s", a->name, a->code);
    lv_obj_clear_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
}

static void pick_chip_cb(lv_event_t *e)    { pick_offer((const airport_t *)lv_event_get_user_data(e)); }
static void pick_open_cb(lv_event_t *e)
{
    pick_pending = NULL;
    lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(pick_msg, "");
    recent_show();
    lv_obj_clear_flag(picker, LV_OBJ_FLAG_HIDDEN);
}
/* Typing mode: hide the preset buttons, show the code box and the keyboard. */
static void pick_typing(bool on)
{
    if (on) {
        lv_obj_add_flag(pick_presets, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(pick_ta, "");
        lv_label_set_text(pick_msg, "3 or 4 letters: ICAO (EGBB) or IATA (BHX)");
        lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(pick_presets, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);
        recent_show();
    }
}

static void pick_type_cb(lv_event_t *e) { pick_typing(true); }

/* The keyboard's tick (READY) or close (CANCEL) key. */
static void pick_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL) {
        pick_typing(false);
        return;
    }
    if (code != LV_EVENT_READY) return;
    const char *typed = lv_textarea_get_text(pick_ta);
    const airport_t *a = find_place(typed);
    if (a) {
        pick_typing(false);
        pick_offer(a);                                     /* name first, then Switch */
    } else {
        lv_label_set_text_fmt(pick_msg, "No airport \"%s\". Try its ICAO (EGBB) or IATA (BHX) code", typed);
        ESP_LOGW(TAG, "Unknown airport code \"%s\"", typed);
    }
}

static void pick_close_cb(lv_event_t *e)
{
    pick_typing(false);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);
}
static void pick_switch_cb(lv_event_t *e)
{
    if (pick_pending) centre_set(pick_pending);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);
}

/* A preset button: the airport travels with it as user_data. */
static void pick_chip(lv_obj_t *parent, const airport_t *a)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, 110, 52);
    lv_obj_add_event_cb(b, pick_chip_cb, LV_EVENT_CLICKED, (void *)a);
    lv_obj_t *l = text(b, a->code, FONT_BIG, lv_color_white());
    lv_obj_center(l);
}

/* A plain flex row that wraps onto a second line if it has to. */
static lv_obj_t *flex_row(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 10, 0);
    lv_obj_set_style_pad_row(r, 10, 0);
    return r;
}

static void build_picker(void)
{
    /* The centre's code in the radar's top-left corner: tap to change it. */
    lv_obj_t *chip = centre_chip = lv_btn_create(lv_scr_act());
    lv_obj_set_size(chip, 96, 44);
    lv_obj_set_pos(chip, 6, 6);
    lv_obj_add_event_cb(chip, pick_open_cb, LV_EVENT_CLICKED, NULL);
    centre_chip_label = text(chip, centre->code, FONT_BIG, lv_color_white());
    lv_obj_center(centre_chip_label);

    picker = lv_obj_create(lv_scr_act());
    lv_obj_set_size(picker, 700, 440);
    lv_obj_center(picker);
    lv_obj_set_style_bg_color(picker, lv_color_hex(0x1b2333), 0);
    lv_obj_set_flex_flow(picker, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(picker, 14, 0);
    text(picker, "Choose the radar's centre", FONT_BIG, lv_color_white());

    pick_presets = flex_row(picker);
    for (size_t i = 0; i < airport_preset_count(); i++) pick_chip(pick_presets, airport_preset(i));
    button(pick_presets, "Type a code", 160, 52, pick_type_cb, NULL);   /* 160: 9 presets still fit 2 rows */

    pick_recent_row = flex_row(picker);                     /* "Recent" + up to 4 buttons */
    text(pick_recent_row, "Recent", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    pick_recent = flex_row(pick_recent_row);
    lv_obj_set_width(pick_recent, 560);
    lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);

    pick_type_row = flex_row(picker);                       /* the code box + a hint */
    pick_ta = lv_textarea_create(pick_type_row);
    lv_textarea_set_one_line(pick_ta, true);
    lv_textarea_set_max_length(pick_ta, 4);
    lv_textarea_set_accepted_chars(pick_ta, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    lv_obj_set_width(pick_ta, 160);
    lv_obj_set_style_text_font(pick_ta, FONT_BIG, 0);
    pick_msg = text(pick_type_row, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_set_width(pick_msg, 470);
    lv_obj_add_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);       /* shown only while typing */

    pick_confirm_row = flex_row(picker);                        /* hidden until you pick */
    pick_name = text(pick_confirm_row, "", FONT_BIG, lv_palette_main(LV_PALETTE_GREEN));
    lv_obj_set_width(pick_name, LV_PCT(100));
    button(pick_confirm_row, "Switch", 150, 52, pick_switch_cb, NULL);
    lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);

    button(picker, "Close", 140, 52, pick_close_cb, NULL);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);

    /* A big keyboard across the bottom of the screen (on top of the picker). */
    pick_kb = lv_keyboard_create(lv_scr_act());
    lv_keyboard_set_mode(pick_kb, LV_KEYBOARD_MODE_TEXT_UPPER);
    lv_keyboard_set_textarea(pick_kb, pick_ta);
    lv_obj_set_size(pick_kb, 800, 240);
    lv_obj_align(pick_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(pick_kb, FONT_BIG, 0);
    lv_obj_add_event_cb(pick_kb, pick_kb_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
}

/* --- Live traffic ------------------------------------------------------------------
 * adsb.c fetches in its own task and posts finished batches to adsb_queue.
 * Each batch replaces the traffic table; the demo traffic shows only until
 * the first batch arrives. Your selection follows the aircraft (by its hex
 * code), not its row number, because the order changes every 5 s.          */
static QueueHandle_t adsb_queue;
#define STALE_S 15                         /* spec: STALE after 15 s without data */
static int64_t last_data_us;               /* when the last live batch arrived (0 = demo) */
static lv_obj_t *adsb_info_label;          /* Settings: details of the last fetch */

/* Status pane line: "8/30  3s" (8 inside the range ring, 30 shown, data 3 s
 * old), or red "STALE 20s" after 15 s without data, or "DEMO" before any.
 * After 60 s without data the aircraft are cleared: better an empty radar
 * than a confident picture that is a minute out of date.                 */
#define DROP_S 60
/* --- Saying plainly when something is wrong (ticket 20) -------------------------------
 * A banner across the top of the radar whenever the picture can't be trusted:
 * no Wi-Fi, no new traffic, or no gliders. It says what, for how long and
 * what the radar is doing about it, so a frozen picture never looks fine.
 * Hidden when all is well; not clickable, so taps reach the aircraft.    */
static lv_obj_t *banner;
static char banner_text[64];
static bool banner_warn;                           /* ticket 21: the mirror shows it the same colour */
static int64_t ogn_lost_us;                        /* when OGN went quiet (0 = connected) */

static void banner_create(void)
{
    banner = lv_label_create(lv_scr_act());
    lv_obj_set_style_text_font(banner, FONT_PANE, 0);
    lv_obj_set_style_text_color(banner, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(banner, LV_OPA_80, 0);
    lv_obj_set_style_radius(banner, 8, 0);
    lv_obj_set_style_pad_hor(banner, 12, 0);
    lv_obj_set_style_pad_ver(banner, 6, 0);
    lv_obj_align(banner, LV_ALIGN_TOP_MID, RADAR_CX - EXAMPLE_LCD_H_RES / 2, 10);   /* top middle of the radar */
    lv_obj_clear_flag(banner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(banner, LV_OBJ_FLAG_HIDDEN);
}

/* Show 'text' (red, or amber if only a warning), or hide it with "".
 * Only touches the screen when the text changes.                      */
static void banner_set(const char *text, bool warning)
{
    if (strcmp(text, banner_text) == 0) return;
    strlcpy(banner_text, text, sizeof(banner_text));
    banner_warn = warning;
    if (!text[0]) { lv_obj_add_flag(banner, LV_OBJ_FLAG_HIDDEN); return; }
    lv_label_set_text(banner, text);
    lv_obj_set_style_bg_color(banner, warning ? lv_palette_darken(LV_PALETTE_AMBER, 3) : lv_palette_darken(LV_PALETTE_RED, 2), 0);
    lv_obj_clear_flag(banner, LV_OBJ_FLAG_HIDDEN);
}

static void banner_update(unsigned age_s)
{
    if (banner == NULL) return;
    char t[64] = "";
    bool warning = false;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    ogn_status_t og;
    ogn_status(&og);
    int64_t now = esp_timer_get_time();
    if (og.connected || source == ADSB_SOURCE_ADSB) ogn_lost_us = 0;
    else if (ogn_lost_us == 0) ogn_lost_us = now;
    unsigned ogn_s = ogn_lost_us ? (unsigned)((now - ogn_lost_us) / 1000000) : 0;

    if (!online) {
        snprintf(t, sizeof(t), "No Wi-Fi: reconnecting");
    } else if (last_data_us != 0 && age_s > DROP_S) {
        snprintf(t, sizeof(t), "No traffic data for %u min: retrying", age_s / 60);
    } else if (last_data_us != 0 && age_s > STALE_S) {
        snprintf(t, sizeof(t), "No new traffic for %u s: retrying", age_s);
    } else if (ogn_s > 60) {                       /* OGN reconnects by itself: a minute's grace */
        snprintf(t, sizeof(t), "No gliders (OGN) for %u min: reconnecting", ogn_s / 60);
        warning = true;
    }
    banner_set(t, warning);
}

static void data_status_show(void)
{
    banner_update(last_data_us ? (unsigned)((esp_timer_get_time() - last_data_us) / 1000000) : 0);
    if (last_data_us == 0) {
        lv_label_set_text_fmt(count_label, "%u ac  DEMO", (unsigned)traffic_n);
        lv_obj_set_style_text_color(count_label, lv_palette_main(LV_PALETTE_GREY), 0);
        return;
    }
    unsigned age = (unsigned)((esp_timer_get_time() - last_data_us) / 1000000);
    if (age > DROP_S && traffic_n > 0) {
        traffic_n = 0;                                   /* too old to trust: clear */
        selected = -1;
        list_show();
        blips_place();
        detail_show();
    }
    if (age > STALE_S) {
        lv_label_set_text_fmt(count_label, "STALE %us", age);
        lv_obj_set_style_text_color(count_label, lv_palette_main(LV_PALETTE_RED), 0);
        return;
    }
    unsigned in_range = 0;
    for (size_t i = 0; i < traffic_n; i++) {
        if (traffic[i].dist_nm <= RANGES_NM[range_idx]) in_range++;
    }
    lv_label_set_text_fmt(count_label, "%u/%u  %us", in_range, (unsigned)traffic_n, age);
    lv_obj_set_style_text_color(count_label, lv_palette_main(LV_PALETTE_GREY), 0);
}

/* Called by the adsb task: where to look. Reading two small values another
 * task may change is fine here: the worst case is one fetch for the old place. */
static void adsb_where(double *lat, double *lon, unsigned *range_nm)
{
    *lat = centre->lat;
    *lon = centre->lon;
    *range_nm = RANGES_NM[range_idx];
}

static void ogn_info_show(void);                   /* with the Source button, below */

/* Runs in the LVGL task: take a batch from the queue (if any). */
static void adsb_timer_cb(lv_timer_t *t)
{
    static uint32_t routes_seen;                     /* a route lookup finished? */
    if (routes_version() != routes_seen) {
        routes_seen = routes_version();
        detail_show();                               /* it may be the selected one's */
    }
    adsb_batch_t *b;
    if (xQueueReceive(adsb_queue, &b, 0) != pdTRUE) {
        data_status_show();                          /* keep the age ticking */
        return;
    }
    last_data_us = esp_timer_get_time();
    if (source == ADSB_SOURCE_OGN) lv_label_set_text(adsb_info_label, "adsb.fi: off (source OGN)");
    else lv_label_set_text_fmt(adsb_info_label, "adsb.fi: %u of %u aircraft shown (%u from OGN), %u blocked, %u KB in %u ms",
                          (unsigned)b->n, (unsigned)b->received, (unsigned)b->from_ogn, (unsigned)b->blocked,
                          (unsigned)((b->bytes + 512) / 1024), (unsigned)b->fetch_ms);
    ogn_info_show();                                 /* ticket 17 */
    char keep[sizeof(traffic[0].hex)] = "";          /* remember who was selected */
    if (selected >= 0) memcpy(keep, traffic[selected].hex, sizeof(keep));

    memcpy(traffic, b->ac, b->n * sizeof(aircraft_t));
    traffic_n = b->n;

    mv_live = true;                                  /* ticket 15: the Movements board */
    mv_clock = b->movements_ready;
    mv_arr_n = b->n_arriving;
    mv_ev_n = b->n_events;
    memcpy(mv_arr, b->arriving, mv_arr_n * sizeof(mv_arriving_t));
    memcpy(mv_ev, b->events, mv_ev_n * sizeof(mv_event_t));
    mv_dep_n = b->n_departing;                       /* stage 4: Departing */
    memcpy(mv_dep, b->departing, mv_dep_n * sizeof(mv_departing_t));
    use_take(b);                                     /* ticket 24: the runway in use */
    free(b);                                         /* we own it now: free it */
    /* The centre may have changed since the fetch began: measure from the current one. */
    traffic_compute_geometry(traffic, traffic_n, centre->lat, centre->lon);
    traffic_sort(traffic, traffic_n);

    selected = -1;
    for (size_t i = 0; keep[0] && i < traffic_n; i++) {
        if (strcmp(traffic[i].hex, keep) == 0) selected = (int)i;   /* same aircraft, new row */
    }
    fix_us = last_data_us;                           /* positions are "now": glide on from here */
    blips_assign();                                  /* same aircraft, same blip; the glide moves them */
    trails_update(last_data_us);                     /* a breadcrumb every 10 s */
    list_show();
    blips_highlight();
    detail_show();
    data_status_show();
    moves_show();                                    /* stage 4: after the re-sort, so taps find the right row */
    for (size_t i = 0; i < traffic_n; i++) {         /* ticket 14: routes for everyone shown */
        if (!traffic[i].blocked) routes_want(traffic[i].callsign, false);   /* known ones cost nothing */
    }
}

/* --- Source: ADS-B, OGN or Both (ticket 17) ----------------------------------------- */
static const char *SOURCE_NAMES[] = { "ADS-B", "OGN", "Both" };
static lv_obj_t *source_btn_label, *ogn_info_label;
static lv_obj_t *slider;                           /* ticket 19: the page can move it too */

static void source_btn_cb(lv_event_t *e)          /* tap: next source, remembered */
{
    source = (source + 1) % 3;
    lv_label_set_text_fmt(source_btn_label, "Source: %s", SOURCE_NAMES[source]);
    adsb_set_source(source);
    settings_save_u8("src", source);
    ESP_LOGI(TAG, "Source: %s", SOURCE_NAMES[source]);
}

/* Settings: how OGN is doing, and is the receiver named like the field
 * (e.g. "EGBB", "5B2") still talking? The spec asks for a warning after
 * 30 minutes of silence.                                                 */
#define RX_QUIET_US (30 * 60 * 1000000LL)
static void ogn_info_show(void)
{
    if (ogn_info_label == NULL) return;
    if (source == ADSB_SOURCE_ADSB) {
        lv_label_set_text(ogn_info_label, "OGN: off (source ADS-B)");
        lv_obj_set_style_text_color(ogn_info_label, lv_palette_main(LV_PALETTE_GREY), 0);
        return;
    }
    ogn_status_t st;
    ogn_status(&st);
    char rx[48];
    int64_t now = esp_timer_get_time();
    bool quiet = st.watched_rx_us == 0 ? now > RX_QUIET_US : now - st.watched_rx_us > RX_QUIET_US;
    if (st.watched_rx_us == 0) snprintf(rx, sizeof(rx), "receiver %s not heard", st.watched_rx);
    else snprintf(rx, sizeof(rx), "receiver %s heard %u min ago", st.watched_rx,
                  (unsigned)((now - st.watched_rx_us) / 60000000LL));
    lv_label_set_text_fmt(ogn_info_label, "OGN: %s, %u shown, %u held back; %s",
                          st.connected ? "connected" : "connecting", (unsigned)st.shown, (unsigned)st.hidden, rx);
    lv_obj_set_style_text_color(ogn_info_label, quiet ? lv_palette_main(LV_PALETTE_AMBER) : lv_palette_main(LV_PALETTE_GREY), 0);
}

/* Settings > Debug opens the Debug panel (defined above, ticket 06). */
static void debug_open_cb(lv_event_t *e) { lv_obj_clear_flag(debug_panel, LV_OBJ_FLAG_HIDDEN); }

static void wifi_setup_tap_cb(lv_event_t *e)        /* a tap only explains */
{
    ESP_LOGI(TAG, "Hold the Wi-Fi setup button for a second to set up Wi-Fi again");
}

/* Ticket 19: hold "Wi-Fi setup" to forget the Wi-Fi and restart into setup.
 * A hold, not a tap: it shouldn't happen by accident.                     */
static void wifi_setup_held_cb(lv_event_t *e)
{
    ESP_LOGW(TAG, "Wi-Fi setup requested: forgetting \"%s\" and restarting", wifi_ssid);
    wifi_creds_forget();
    esp_restart();
}

/* --- The weather (ticket 23) ---------------------------------------------------------
 * weather.c fetches the METAR and TAF for the radar's centre in the
 * background; here, in the LVGL task, we take a copy when there's a new one
 * (weather_version) and show it on the Wx tab. Like Movements, the tab is
 * rebuilt only when it's showing. Once a minute the age is brought up to date.
 * The corner chip's edge takes the flight category's colour: green VFR,
 * blue MVFR, red IFR, magenta LIFR (aviationweather.gov's colours).      */
#define WX_OLD_S       (90 * 60)                   /* a METAR this old: amber, "old"   */
#define WX_CROSS_WARN  15                          /* knots: crosswind (gusts too) in amber */
static weather_t *wx;                              /* in PSRAM: about 1.4 KB  */
static lv_obj_t *wx_age_label;                     /* "17:50Z, 12 min ago" on the Wx tab */
static lv_obj_t *weather_info_label;               /* Settings: how it's going */
static lv_obj_t *wx_use_label, *wx_use_note, *wx_use_list;   /* ticket 24: top of the Wx tab */

/* "17:50Z, 12 min ago" (or just "17:50Z" until the clock is set). */
static int wx_age_text(char *out, size_t len)
{
    struct tm z;
    gmtime_r(&wx->r.obs, &z);
    time_t now = time(NULL);
    if (now < 1700000000 || wx->r.obs == 0 || now < wx->r.obs) {
        snprintf(out, len, "%02d:%02dZ", z.tm_hour, z.tm_min);
        return 0;
    }
    int age = (int)(now - wx->r.obs);
    if (age < 120 * 60) snprintf(out, len, "%02d:%02dZ, %d min ago", z.tm_hour, z.tm_min, age / 60);
    else snprintf(out, len, "%02d:%02dZ, %d h ago", z.tm_hour, z.tm_min, age / 3600);
    return age;
}

static lv_obj_t *wx_line(const char *t, lv_color_t color, bool wrap)
{
    lv_obj_t *l = text(wx_view, t, FONT_PANE, color);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, wrap ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    return l;
}

static void wx_chip_show(void)
{
    if (centre_chip == NULL || wx == NULL) return;
    bool show = wx->have && strcmp(wx->code, centre->code) == 0 && wx->r.cat != WX_CAT_UNKNOWN;
    lv_obj_set_style_border_width(centre_chip, show ? 4 : 0, 0);
    if (show) lv_obj_set_style_border_color(centre_chip, lv_color_hex(wx_cat_rgb(wx->r.cat)), 0);
}

/* Ticket 24: the wind along the runway in use, in knots (+ head, - tail),
 * or NAN if there's no steady wind for this airport. The same sum as
 * wx_runways(): speed x cos(wind direction - the way they go).          */
static float use_head_kt(void)
{
    if (use == NULL || use->rwy < 0 || strcmp(use->code, centre->code) != 0) return NAN;
    if (wx == NULL || !wx->have || strcmp(wx->code, centre->code) != 0 || wx->r.wspd <= 0 || wx->r.wdir < 0) return NAN;
    return wx->r.wspd * cosf((wx->r.wdir - use->hdg) * (float)M_PI / 180.0f);
}

/* Ticket 24: what the radar shows (the bar, the name), from 'use'. */
static void use_radar_update(void)
{
    int r = -1;
    uint8_t e = 0;
    char nm[16] = "";
    bool tail = false;
    if (use && use->rwy >= 0 && strcmp(use->code, centre->code) == 0) {
        r = use->rwy;
        e = use->end;
        strlcpy(nm, use->names, sizeof(nm));
        float h = use_head_kt();
        tail = !isnan(h) && lroundf(h) <= -1;
    }
    if (r == use_rwy && e == use_end && tail == use_tail && strcmp(nm, use_names) == 0) return;
    use_rwy = r;                                       /* changed: draw it again */
    use_end = e;
    use_tail = tail;
    strlcpy(use_names, nm, sizeof(use_names));
    if (rwy_obj) lv_obj_invalidate(rwy_obj);
}

static void set_text(lv_obj_t *l, const char *t)    /* only if it changed: no needless redraws */
{
    if (l && strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

/* Ticket 24: the top of the Wx tab. "In use: 33, 4 kt tailwind" (amber),
 * how sure ("3 of the last 4 movements"), and the newest three.         */
static void use_tab_update(void)
{
    if (wx_use_label == NULL || use == NULL) return;
    lv_color_t c = lv_palette_main(LV_PALETTE_GREY);
    char t[64], n[72], list[160] = "";
    time_t now = time(NULL);
    if (centre->rwy_count == 0) {
        strlcpy(t, "In use: no runways known here", sizeof(t));
        n[0] = '\0';
    } else if (strcmp(use->code, centre->code) != 0 || use->rwy < 0) {
        strlcpy(t, "In use: none seen yet", sizeof(t));
        strlcpy(n, "Watching for aircraft lined up with a runway", sizeof(n));
    } else {
        float h = use_head_kt();
        long k = isnan(h) ? 0 : labs(lroundf(h));
        if (k == 0) snprintf(t, sizeof(t), "In use: %s", use->names);
        else snprintf(t, sizeof(t), "In use: %s, %ld kt %s", use->names, k, h < 0 ? "tailwind" : "headwind");
        c = (!isnan(h) && lroundf(h) <= -1) ? lv_palette_main(LV_PALETTE_AMBER) : lv_color_white();
        long ago = now > use->newest ? (long)(now - use->newest) / 60 : 0;
        if (use->of == 1) snprintf(n, sizeof(n), "From 1 movement, %ld min ago", ago);
        else snprintf(n, sizeof(n), "%u of the last %u movements; newest %ld min ago", use->votes, use->of, ago);
    }
    if (strcmp(use->code, centre->code) == 0) {
        for (size_t i = 0; i < use->n_seen && i < 3; i++) {   /* "BAW5PQ took off 27L, 3 min ago" */
            const ru_seen_t *e = &use->seen[i];
            long m = now > e->when ? (long)(now - e->when) / 60 : 0;
            size_t len = strlen(list);
            snprintf(list + len, sizeof(list) - len, "%s%s %s %s, %ld min ago", len ? "\n" : "",
                     e->callsign, e->arrival ? "landed" : "took off", e->name, m);
        }
    }
    set_text(wx_use_label, t);
    lv_obj_set_style_text_color(wx_use_label, c, 0);
    set_text(wx_use_note, n);
    set_text(wx_use_list, list);
}

static void use_take(const adsb_batch_t *b)
{
    if (use == NULL || !b->use_ready) return;
    *use = b->use;                                     /* a copy: the batch is freed next */
    use_radar_update();
    use_tab_update();
}

/* Stage 3: the arrow and the favoured runway, from the weather we have. */
static void wx_radar_update(void)
{
    use_radar_update();                                /* ticket 24: the wind may make it a tailwind */
    int fav = -1, deg = -1;
    char txt[16] = "";                                 /* "12G22" (room for any two numbers) */
    bool dim = false;
    if (wx && wx->have && strcmp(wx->code, centre->code) == 0 && wx->r.wspd > 0 && wx->r.wdir >= 0) {
        wx_rwy_t rw[12];
        int best;
        size_t n = wx_runways(&wx->r, centre, rw, 12, &best);
        if (best >= 0 && (size_t)best < n) fav = rw[best].idx;
        deg = wx->r.wdir;
        if (wx->r.wgst > wx->r.wspd) snprintf(txt, sizeof(txt), "%dG%d", wx->r.wspd, wx->r.wgst);
        else snprintf(txt, sizeof(txt), "%d", wx->r.wspd);
        time_t now = time(NULL);
        dim = wx->dist_nm > 0 || (now > 1700000000 && wx->r.obs && now - wx->r.obs > WX_OLD_S);
    }
    if (fav == wx_fav && deg == wx_arrow_deg && dim == wx_arrow_dim && strcmp(txt, wx_arrow_text) == 0) return;
    bool flip = WIND_FROM_SOUTH(deg) != WIND_FROM_SOUTH(wx_arrow_deg);
    wx_fav = fav;                                      /* changed: draw it again */
    wx_arrow_deg = deg;
    if (flip) radar_draw_background();                 /* the code changes sides: out of the arrow's way */
    wx_arrow_dim = dim;
    strlcpy(wx_arrow_text, txt, sizeof(wx_arrow_text));
    if (rwy_obj) lv_obj_invalidate(rwy_obj);
}

static void wx_fill(void);

/* Ticket 25: an AWOS sends a new report every minute, and each one rebuilds
 * the tab. Put the reader back where they were, not at the top.          */
static void wx_show(void)
{
    if (wx_view == NULL || wx == NULL || lv_obj_has_flag(wx_view, LV_OBJ_FLAG_HIDDEN)) return;
    lv_coord_t y = lv_obj_get_scroll_y(wx_view);
    wx_fill();
    if (y > 0) {
        lv_obj_update_layout(wx_view);                  /* how tall it is now ... */
        lv_obj_scroll_to_y(wx_view, y, LV_ANIM_OFF);    /* ... so LVGL can scroll back (as far as it goes) */
    }
}

static void wx_fill(void)
{
    wx_age_label = NULL;                                /* about to go, with the rest */
    lv_obj_clean(wx_view);
    lv_color_t grey = lv_palette_main(LV_PALETTE_GREY), amber = lv_palette_main(LV_PALETTE_AMBER);
    wx_use_label = wx_line("", grey, true);             /* ticket 24: the runway in use, first */
    wx_use_note = wx_line("", grey, true);
    lv_obj_set_style_text_font(wx_use_note, &lv_font_montserrat_16, 0);
    wx_use_list = wx_line("", grey, true);
    lv_obj_set_style_text_font(wx_use_list, &lv_font_montserrat_16, 0);
    lv_obj_set_style_pad_bottom(wx_use_list, 8, 0);
    use_tab_update();
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    if (strcmp(wx->code, centre->code) != 0) {         /* nothing yet for this airport */
        wx_line(online ? "Asking aviationweather.gov..." : "Weather needs Wi-Fi", grey, true);
        return;
    }
    if (!wx->have) {
        char t[64];
        snprintf(t, sizeof(t), "No METAR within %d nm of %s", WEATHER_NEAR_NM, centre->code);
        wx_line(t, grey, true);
        return;
    }
    const wx_report_t *r = &wx->r;
    char t[112];

    lv_obj_t *row = list_row(wx_view);                  /* EGBB  VFR  17:50Z, 12 min ago */
    lv_obj_set_style_pad_column(row, 8, 0);
    cell(row, r->station, 62, LV_TEXT_ALIGN_LEFT, lv_color_white());
    cell(row, wx_cat_name(r->cat), 58, LV_TEXT_ALIGN_LEFT, lv_color_hex(wx_cat_rgb(r->cat)));
    int age = wx_age_text(t, sizeof(t));
    wx_age_label = cell(row, t, 158, LV_TEXT_ALIGN_RIGHT, age > WX_OLD_S ? amber : grey);
    lv_obj_set_style_text_font(wx_age_label, &lv_font_montserrat_16, 0);
    if (wx->awos) {                                     /* ticket 25: its own, every minute */
        snprintf(t, sizeof(t), "%s's own weather station (AWOS)", centre->code);
        wx_line(t, lv_palette_main(LV_PALETTE_GREEN), true);
    } else if (wx->dist_nm > 0) {                       /* a stand-in: say so, every time */
        snprintf(t, sizeof(t), "%s has none: from %s, %ld nm", centre->code, r->station, lroundf(wx->dist_nm));
        wx_line(t, amber, true);
    }
    wx_wind_text(r, t, sizeof(t));
    char w2[160];                                       /* room for any of the texts above */
    snprintf(w2, sizeof(w2), "Wind %s", t);
    wx_line(w2, lv_color_white(), false);
    wx_vis_text(r, t, sizeof(t));
    snprintf(w2, sizeof(w2), "Vis %s%s%s", t, r->weather[0] ? "  " : "", r->weather);
    wx_line(w2, lv_color_white(), false);
    wx_cloud_text(r, t, sizeof(t));
    snprintf(w2, sizeof(w2), "Cloud %s", t);
    wx_line(w2, lv_color_white(), true);
    char tq[32];
    wx_temp_text(r, t, sizeof(t));
    wx_qnh_text(r, tq, sizeof(tq));
    snprintf(w2, sizeof(w2), "%s   %s", t, tq);
    wx_line(w2, lv_color_white(), false);

    /* Each runway's into-wind end: headwind, and crosswind (with gusts). */
    wx_rwy_t rw[12];
    int best;
    size_t n = wx_runways(r, centre, rw, 12, &best);
    if (n == 0) {
        wx_line("No runways known here", grey, false);
    } else if (best < 0) {
        wx_line(r->wspd == 0 ? "Calm: any runway" : "No steady wind: no favourite", grey, false);
    } else {
        lv_obj_t *head = list_row(wx_view);
        cell(head, "Rwy", 64, LV_TEXT_ALIGN_LEFT, grey);
        cell(head, "Head", 72, LV_TEXT_ALIGN_RIGHT, grey);
        cell(head, "Cross", 140, LV_TEXT_ALIGN_RIGHT, grey);
        for (size_t i = 0; i < n; i++) {
            const wx_rwy_t *e = &rw[i];
            lv_obj_t *rr = list_row(wx_view);
            snprintf(t, sizeof(t), "%s%s", e->approx ? "~" : "", e->name);
            cell(rr, t, 64, LV_TEXT_ALIGN_LEFT, (int)i == best ? lv_palette_main(LV_PALETTE_GREEN) : lv_color_white());
            snprintf(t, sizeof(t), "%ld", lroundf(e->head_kt));
            cell(rr, t, 72, LV_TEXT_ALIGN_RIGHT, e->head_kt < -0.5f ? amber : lv_color_white());   /* tailwind */
            long c = labs(lroundf(e->cross_kt)), g = labs(lroundf(e->gust_cross_kt));
            const char *side = c == 0 ? "" : e->cross_kt > 0 ? " R" : " L";
            if (g > c) snprintf(t, sizeof(t), "%ld%s, G%ld", c, side, g);
            else snprintf(t, sizeof(t), "%ld%s", c, side);
            cell(rr, t, 140, LV_TEXT_ALIGN_RIGHT, (g > c ? g : c) >= WX_CROSS_WARN ? amber : lv_color_white());
        }
    }
    wx_line(wx->awos ? "METAR (from the AWOS, each minute)" : "METAR", grey, false);
    wx_line(r->raw, lv_palette_main(LV_PALETTE_LIGHT_BLUE), true);
    if (r->taf[0]) {
        if (wx->awos && wx->taf_nm > 0) {               /* ticket 25: a neighbour's forecast: whose */
            snprintf(t, sizeof(t), "TAF: %s's, %ld nm away", wx->taf_from, lroundf(wx->taf_nm));
            wx_line(t, grey, false);
        } else {
            wx_line("TAF", grey, false);
        }
        wx_line(r->taf, lv_palette_main(LV_PALETTE_LIGHT_BLUE), true);
    }
    lv_obj_t *src = wx_line(wx->awos ? "The AWOS: online.saiawos.com. TAF: aviationweather.gov (NOAA). For interest: not a briefing."
                                     : "aviationweather.gov (NOAA). For interest: not a briefing.", grey, true);
    lv_obj_set_style_text_font(src, &lv_font_montserrat_16, 0);
}

/* Runs in the LVGL task, once a second: anything new? The tab is redrawn
 * only when the report itself changes (a redraw scrolls back to the top,
 * which is no fun halfway down a TAF); once a minute just the age moves on. */
static void weather_timer_cb(lv_timer_t *t)
{
    static uint32_t seen;
    static int ticks;
    static char shown[48];                             /* which report the tab shows */
    if (wx == NULL) return;
    if (weather_version() != seen) {
        seen = weather_version();
        weather_get(wx);
        wx_chip_show();
        wx_radar_update();                             /* stage 3 */
        char key[48];
        snprintf(key, sizeof(key), "%s %d%d %s %ld %u", wx->code, wx->have, wx->none_near, wx->r.station,
                 (long)wx->r.obs, (unsigned)strlen(wx->r.taf));
        if (strcmp(key, shown) != 0) {
            strlcpy(shown, key, sizeof(shown));
            wx_show();
        }
        ticks = 59;                                    /* the Settings line: now */
    }
    if (++ticks < 60) return;
    ticks = 0;                                         /* once a minute: */
    wx_radar_update();                                 /* an hour and a half old: fainter */
    use_tab_update();                                  /* ticket 24: "newest 3 min ago" */
    char a[40] = "nothing yet";
    if (wx_age_label && wx->have) {
        int age = wx_age_text(a, sizeof(a));
        lv_label_set_text(wx_age_label, a);
        lv_obj_set_style_text_color(wx_age_label, lv_palette_main(age > WX_OLD_S ? LV_PALETTE_AMBER : LV_PALETTE_GREY), 0);
    }
    if (weather_info_label) {
        weather_stats_t st;
        weather_stats(&st);
        if (wx->have) wx_age_text(a, sizeof(a));
        else if (strcmp(wx->code, centre->code) == 0) snprintf(a, sizeof(a), "none within %d nm", WEATHER_NEAR_NM);
        lv_label_set_text_fmt(weather_info_label, "Weather: %s%s %s; %" PRIu32 " asked, %" PRIu32 " failed%s",
                              wx->have ? wx->r.station : "", wx->have && wx->awos ? " AWOS" : "", a, st.asked, st.failed,
                              st.failed ? (st.last_status ? " (server busy)" : " (network)") : "");
    }
}

/* --- The mirror (ticket 21) ----------------------------------------------------------
 * Once a second the screen task writes down what it is showing, as JSON
 * (mirror_json.c), and hands it to mirror.c, which serves it as /data.json.
 * Here, in the LVGL task, everything is consistent: the same table, centre
 * and selection the radar is drawing at this moment.                    */
static char *mirror_buf;                           /* 24 KB, in PSRAM (stage 3: routes and airlines) */
static lv_obj_t *routes_info_label;                /* stage 3: Settings, how lookups are going */
#define MIRROR_BUF (24 * 1024)

static void mirror_timer_cb(lv_timer_t *t)
{
    if (mirror_buf == NULL) return;
    time_t now = time(NULL);
    bool clock_ok = now > 1700000000;
    struct tm lt = { 0 }, ut = { 0 };
    char abbr[8] = "";
    int off_min = 0;
    if (clock_ok) {                                /* local time = UTC + this many minutes */
        localtime_r(&now, &lt);
        gmtime_r(&now, &ut);
        int days = lt.tm_yday - ut.tm_yday;
        if (days > 1) days = -1;                   /* across New Year */
        if (days < -1) days = 1;
        off_min = days * 1440 + (lt.tm_hour - ut.tm_hour) * 60 + (lt.tm_min - ut.tm_min);
        strftime(abbr, sizeof(abbr), "%Z", &lt);
    }
    int64_t us = esp_timer_get_time();
    mirror_state_t s = {
        .ac = traffic, .n = traffic_n,
        .fix_age_ms = fix_us ? (us - fix_us) / 1000 : -1,
        .selected = (selected >= 0 && (size_t)selected < traffic_n) ? traffic[selected].hex : "",
        .centre = centre, .runways = RUNWAYS, .watched = watched, .linked = linked,
        .range_nm = RANGES_NM[range_idx], .source = source, .sweep = sweep_on, .brightness = brightness,
        .banner = banner_text, .banner_warning = banner_warn,
        .now = clock_ok ? now : 0, .utc_offset_min = off_min, .zone_abbr = abbr, .h12 = clock_12h,
        .movements_ready = mv_clock,
        .arr = mv_arr, .n_arr = mv_arr_n, .dep = mv_dep, .n_dep = mv_dep_n, .ev = mv_ev, .n_ev = mv_ev_n,
        .version = esp_app_get_description()->version,
        .route = routes_get,
        .airline = routes_airline,                 /* stage 3 */
        /* Ticket 23, stage 3: the weather, if it's for this centre. */
        .wx = (wx && wx->have && strcmp(wx->code, centre->code) == 0) ? &wx->r : NULL,
        .wx_dist_nm = wx ? wx->dist_nm : 0,
        .wx_none_near = wx && !wx->have && wx->none_near && strcmp(wx->code, centre->code) == 0,
        .wx_awos = wx && wx->have && wx->awos && strcmp(wx->code, centre->code) == 0,   /* ticket 25 */
        .wx_taf_from = wx ? wx->taf_from : "",
        .wx_taf_nm = wx ? wx->taf_nm : 0,
        .use = use,                                /* ticket 24: mirror_json checks it's this centre's */
    };
    if (routes_info_label) {                       /* stage 3: Settings, once a second, if it changed */
        routes_stats_t rs;
        routes_stats(&rs);
        char t[96];
        int n = snprintf(t, sizeof(t), "Routes: %" PRIu32 " found (%" PRIu32 " from adsbdb), %" PRIu32 " unknown, %" PRIu32 " failed",
                         rs.found, rs.found_adsbdb, rs.unknown, rs.failed);
        if (rs.failed && n > 0 && n < (int)sizeof(t))
            snprintf(t + n, sizeof(t) - n, " (last: %s HTTP %d)", rs.last_host, rs.last_status);
        if (strcmp(t, lv_label_get_text(routes_info_label)) != 0) lv_label_set_text(routes_info_label, t);
    }
    size_t len = mirror_json(mirror_buf, MIRROR_BUF, &s);
    if (len) mirror_publish(mirror_buf, len);
    else ESP_LOGW(TAG, "Mirror: the picture didn't fit in %d bytes", MIRROR_BUF);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    if (range_idx >= RANGE_COUNT) range_idx = 3;

    /* ---- Radar, left 480 x 480: a canvas whose pixels live in PSRAM ---- */
    radar_buf = heap_caps_malloc(LV_CANVAS_BUF_SIZE_TRUE_COLOR(RADAR_SIZE, RADAR_SIZE), MALLOC_CAP_SPIRAM);
    if (radar_buf) {
        radar_canvas = lv_canvas_create(scr);
        lv_canvas_set_buffer(radar_canvas, radar_buf, RADAR_SIZE, RADAR_SIZE, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(radar_canvas, 0, 0);
        ESP_LOGI(TAG, "Radar canvas: %u bytes in PSRAM",
                 (unsigned)LV_CANVAS_BUF_SIZE_TRUE_COLOR(RADAR_SIZE, RADAR_SIZE));
    } else {
        ESP_LOGE(TAG, "No PSRAM for the radar canvas");
    }

    sweep_create();                                     /* on top of the canvas */
    sweep_timer = lv_timer_create(sweep_timer_cb, SWEEP_FRAME_MS, NULL);
    lv_disp_get_default()->driver->monitor_cb = refr_monitor_cb;   /* count redrawn pixels */
    sweep_update_running();                             /* saved choice: on or off */
    blips_create();                                     /* aircraft, on top of the sweep */
    runways_create();                                   /* stage 4: the runways, on top of the aircraft */
    banner_create();                                    /* ticket 20: on top of everything on the radar */

    /* ---- Right top: two tabs. Flights (a header row, then rows that
     * scroll) or Movements (ticket 15). ---- */
    list_styles_init();
    lv_obj_t *list = pane(488, 0, 312, 300);
    tab_flights = tab(list, "Flights", 0, 80, tab_flights_cb);     /* ticket 23: 80 + 4 + 128 + 4 + 78 = 294, */
    tab_moves   = tab(list, "Movements", 84, 128, tab_moves_cb);   /* the pane's inside width            */
    tab_wx      = tab(list, "Wx", 216, 78, tab_wx_cb);
    lv_obj_add_event_cb(tab_moves, tab_moves_held_cb, LV_EVENT_LONG_PRESSED, NULL);   /* ticket 18 */
    flights_view = lv_obj_create(list);
    lv_obj_remove_style_all(flights_view);
    lv_obj_set_size(flights_view, LV_PCT(100), 244);
    lv_obj_set_pos(flights_view, 0, 38);
    lv_obj_clear_flag(flights_view, LV_OBJ_FLAG_SCROLLABLE);
    moves_view = lv_obj_create(list);
    lv_obj_remove_style_all(moves_view);
    lv_obj_set_size(moves_view, LV_PCT(100), 244);
    lv_obj_set_pos(moves_view, 0, 38);
    lv_obj_set_flex_flow(moves_view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(moves_view, LV_DIR_VER);           /* drag to scroll */
    wx_view = lv_obj_create(list);                           /* ticket 23: the weather, the same way */
    lv_obj_remove_style_all(wx_view);
    lv_obj_set_size(wx_view, LV_PCT(100), 244);
    lv_obj_set_pos(wx_view, 0, 38);
    lv_obj_set_flex_flow(wx_view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(wx_view, LV_DIR_VER);
    lv_obj_t *head = list_row(flights_view);
    cell(head, "Flight", 104, LV_TEXT_ALIGN_LEFT, lv_palette_main(LV_PALETTE_GREY));
    cell(head, "Alt", 76, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    cell(head, "", 24, LV_TEXT_ALIGN_CENTER, lv_palette_main(LV_PALETTE_GREY));
    cell(head, "nm", 56, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    list_rows = lv_obj_create(flights_view);
    lv_obj_remove_style_all(list_rows);
    lv_obj_set_size(list_rows, LV_PCT(100), 210);      /* about 6 rows visible; drag to scroll */
    lv_obj_align(list_rows, LV_ALIGN_TOP_LEFT, 0, 34);
    lv_obj_set_flex_flow(list_rows, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list_rows, LV_DIR_VER);

    /* ---- Detail pane: the selected flight ---- */
    lv_obj_t *detail = pane(488, 308, 156, 172);
    lv_obj_set_flex_flow(detail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(detail, 2, 0);
    d_call  = text(detail, "", FONT_BIG,  lv_color_white());
    d_reg   = text(detail, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    d_alt   = text(detail, "", FONT_PANE, lv_color_white());
    d_speed = text(detail, "", FONT_PANE, lv_color_white());
    d_route = text(detail, "", FONT_PANE, lv_palette_main(LV_PALETTE_LIGHT_BLUE));
    d_where = text(detail, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    d_desc  = text(detail, "", FONT_PANE, lv_color_white());       /* page 2 */
    lv_obj_set_size(d_desc, LV_PCT(100), 48);                       /* two lines, then "..." */
    lv_label_set_long_mode(d_desc, LV_LABEL_LONG_DOT);
    d_from  = text(detail, "", FONT_PANE, lv_palette_main(LV_PALETTE_LIGHT_BLUE));
    d_to    = text(detail, "", FONT_PANE, lv_palette_main(LV_PALETTE_LIGHT_BLUE));
    lv_obj_set_width(d_from, LV_PCT(100));                          /* long names end in "..." */
    lv_obj_set_width(d_to, LV_PCT(100));
    lv_label_set_long_mode(d_from, LV_LABEL_LONG_DOT);
    lv_label_set_long_mode(d_to, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(detail, LV_OBJ_FLAG_CLICKABLE);                 /* tap: the other page */
    lv_obj_add_event_cb(detail, detail_tapped_cb, LV_EVENT_CLICKED, NULL);
    d_hint  = text(detail, "Tap a\nflight", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));

    /* ---- Status pane: clocks, count, range and settings buttons ---- */
    lv_obj_t *status = pane(652, 308, 148, 172);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(status, 4, 0);
    local_label = text(status, "--:--:--", FONT_BIG, lv_color_white());
    lv_obj_add_flag(local_label, LV_OBJ_FLAG_CLICKABLE);   /* tap: 12 / 24 h */
    lv_obj_add_event_cb(local_label, local_time_tapped_cb, LV_EVENT_CLICKED, NULL);
    zulu_label = text(status, "--:--Z", FONT_BIG, lv_palette_main(LV_PALETTE_AMBER));
    count_label = text(status, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_t *row = lv_obj_create(status);                 /* two buttons side by side */
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    button(row, "", 76, 44, range_btn_cb, &range_btn_label);
    gear_btn = button(row, LV_SYMBOL_SETTINGS, 48, 44, settings_open_cb, NULL);
    show_range();
    list_show();                                           /* fill the list (needs count_label) */
    tabs_show(TAB_FLIGHTS);                                /* Flights first */
    detail_show();                                         /* "Tap a flight" until you do */

    /* ---- Settings panel (hidden): tickets 03-06 live here now ---- */
    settings_panel = lv_obj_create(scr);
    lv_obj_set_size(settings_panel, 620, 440);
    lv_obj_center(settings_panel);
    lv_obj_set_style_bg_color(settings_panel, lv_color_hex(0x1b2333), 0);
    lv_obj_set_flex_flow(settings_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(settings_panel, 10, 0);
    text(settings_panel, "Settings", FONT_BIG, lv_color_white());

    lv_obj_t *brow = lv_obj_create(settings_panel);         /* brightness row */
    lv_obj_remove_style_all(brow);
    lv_obj_set_size(brow, LV_PCT(100), 40);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(brow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(brow, 16, 0);
    text(brow, "Brightness", FONT_PANE, lv_color_white());
    slider = lv_slider_create(brow);
    lv_slider_set_range(slider, 20, 100);                   /* never fully black */
    lv_slider_set_value(slider, brightness, LV_ANIM_OFF);
    lv_obj_set_size(slider, 300, 20);
    lv_obj_add_event_cb(slider, slider_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, slider_released_cb, LV_EVENT_RELEASED, NULL);
    pct_label = text(brow, "", FONT_PANE, lv_color_white());

    lv_obj_t *brow2 = lv_obj_create(settings_panel);        /* button row */
    lv_obj_remove_style_all(brow2);
    lv_obj_set_size(brow2, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(brow2, LV_FLEX_FLOW_ROW_WRAP);     /* wraps to a 2nd line if needed */
    lv_obj_set_style_pad_row(brow2, 10, 0);
    lv_obj_set_style_pad_column(brow2, 10, 0);
    button(brow2, ZONES[zone_idx < ZONE_COUNT ? zone_idx : 0].label, 130, 52, zone_btn_cb, &zone_btn_label);
    button(brow2, clock_12h ? "12 h" : "24 h", 90, 52, h12_btn_cb, &h12_btn_label);
    button(brow2, "Screen off", 150, 52, screen_off_cb, NULL);
    button(brow2, "Debug", 110, 52, debug_open_cb, NULL);
    lv_obj_t *ws = button(brow2, "Wi-Fi setup (hold)", 230, 52, wifi_setup_tap_cb, NULL);   /* ticket 19 */
    lv_obj_add_event_cb(ws, wifi_setup_held_cb, LV_EVENT_LONG_PRESSED, NULL);
    button(brow2, sweep_on ? "Sweep on" : "Sweep off", 140, 52, sweep_btn_cb, &sweep_btn_label);
    char src_text[24];
    snprintf(src_text, sizeof(src_text), "Source: %s", SOURCE_NAMES[source <= 2 ? source : 2]);
    button(brow2, src_text, 190, 52, source_btn_cb, &source_btn_label);

    date_label   = text(settings_panel, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    wifi_label   = text(settings_panel, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    uptime_label = text(settings_panel, "Uptime 0 s", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_t *boots = text(settings_panel, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_label_set_text_fmt(boots, "Boot #%" PRIu32, boot_count);
    mem_label    = text(settings_panel, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    adsb_info_label = text(settings_panel, "adsb.fi: waiting for Wi-Fi", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    ogn_info_label = text(settings_panel, "OGN: starting", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    routes_info_label = text(settings_panel, "Routes: none yet", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));   /* stage 3 */
    weather_info_label = text(settings_panel, "Weather: nothing yet", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));   /* ticket 23 */
    lv_obj_set_width(ogn_info_label, LV_PCT(100));                  /* long: wraps */
    night_label  = text(settings_panel, "Night mode on", FONT_PANE, lv_palette_main(LV_PALETTE_AMBER));
    lv_obj_add_flag(night_label, LV_OBJ_FLAG_HIDDEN);
    version_label = text(settings_panel, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));   /* ticket 20 */
    lv_label_set_text_fmt(version_label, on_trial ? "Version %s (new: on trial)" : "Version %s", esp_app_get_description()->version);
    if (update_note[0]) text(settings_panel, update_note, FONT_PANE, lv_palette_main(LV_PALETTE_AMBER));
    crash_label  = text(settings_panel, last_crash, FONT_PANE, lv_palette_main(LV_PALETTE_RED));
    lv_obj_add_flag(crash_label, LV_OBJ_FLAG_CLICKABLE);    /* tap to clear */
    lv_obj_add_event_cb(crash_label, crash_label_tapped_cb, LV_EVENT_CLICKED, NULL);
    if (last_crash[0] == 0) lv_obj_add_flag(crash_label, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_set_style_bg_color(gear_btn, lv_palette_main(LV_PALETTE_RED), 0);  /* red gear: a crash report is waiting */
    button(settings_panel, "Close", 140, 48, settings_close_cb, NULL);
    lv_obj_add_flag(settings_panel, LV_OBJ_FLAG_HIDDEN);

    /* ---- Top layer: dimming sheet and wake catcher (ticket 03) ---- */
    dim_sheet = full_screen_layer(lv_layer_top());
    lv_obj_clear_flag(dim_sheet, LV_OBJ_FLAG_CLICKABLE);
    wake_catcher = full_screen_layer(lv_layer_top());
    lv_obj_set_style_bg_opa(wake_catcher, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(wake_catcher, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(wake_catcher, wake_cb, LV_EVENT_CLICKED, NULL);
    apply_brightness(brightness);

    build_picker();                                  /* corner chip + hidden picker */
    build_debug_panel();                             /* hidden until Settings > Debug */
    full_page_create();                              /* stage 3: last, so it covers everything */
    lv_timer_create(ui_queue_timer_cb, 100, NULL);   /* drain the queue 10x a second */
    lv_timer_create(screen_wdt_cb, 1000, NULL);      /* ticket 20: the screen task is alive */
    if (on_trial) lv_timer_create(ota_trial_cb, 1000, NULL);   /* stage 3: keep it, or go back */
    lv_timer_create(clock_timer_cb, 250, NULL);      /* clock: check 4x a second    */
    lv_timer_create(adsb_timer_cb, 200, NULL);       /* live traffic: check 5x a second */
    lv_timer_create(mirror_timer_cb, 1000, NULL);    /* ticket 21: the picture as data, once a second */
    lv_timer_create(weather_timer_cb, 1000, NULL);   /* ticket 23: new weather? */
    lv_timer_create(motion_timer_cb, MOTION_TICK_MS, NULL);   /* gliding: 3 blips every 100 ms */
    lv_timer_create(declutter_timer_cb, DECLUTTER_MS, NULL);  /* crowded labels take turns */
}

/* Apply what the settings page sent: only what changed, each the way its
 * button does it (same functions, same NVS keys). Runs in the LVGL task.  */
static void config_apply(void)
{
    radar_config_t c;
    portENTER_CRITICAL(&cfg_lock);
    c = cfg_pending;
    portEXIT_CRITICAL(&cfg_lock);

    if (c.site >= 1 && c.site <= SITE_COUNT) {               /* a site: its centre and clock win */
        const site_t *s = &SITES[c.site - 1];
        strlcpy(c.centre, s->code, sizeof(c.centre));
        c.zone = s->zone;
        c.night_from = s->night_from;                        /* ticket 20: its nights too */
        c.night_to = s->night_to;
        c.night_off = s->night_off;
    }
    bool home_moved = c.home_set != home_set ||
                      (c.home_set && (c.home_lat != home_place.lat || c.home_lon != home_place.lon));
    if (home_moved) {
        home_set = c.home_set;
        home_place.lat = c.home_lat;
        home_place.lon = c.home_lon;
        nvs_handle_t h;                                      /* saved, or forgotten */
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            if (home_set) {
                nvs_set_i32(h, "hla", (int32_t)lroundf(home_place.lat * 1e6f));
                nvs_set_i32(h, "hlo", (int32_t)lroundf(home_place.lon * 1e6f));
            } else {
                nvs_erase_key(h, "hla");
                nvs_erase_key(h, "hlo");
            }
            nvs_commit(h);
            nvs_close(h);
        }
        ESP_LOGI(TAG, "Home position %s", home_set ? "saved" : "forgotten");   /* never where: logs get shared */
    }
    if (c.linked != linked) {
        linked = c.linked;
        settings_save_u8("lnk", linked);
    }
    const airport_t *a = find_place(c.centre);
    if (!a && centre == &home_place) a = airport_preset(0);  /* HOME forgotten while centred there */
    if (a && (a != centre || (a == &home_place && home_moved))) centre_set(a);   /* Movements follows, if linked */
    if (!linked) {
        const airport_t *w = find_place(c.watched);
        if (w) watched_set(w);
    } else {
        watched_set(centre);                                 /* just linked: catch up */
    }
    for (uint8_t i = 0; i < RANGE_COUNT; i++) {
        if (RANGES_NM[i] == c.range_nm && i != range_idx) {
            range_idx = i;
            show_range();
            settings_save_u8("rng", range_idx);
        }
    }
    if (c.brightness != brightness && c.brightness >= 20 && c.brightness <= 100) {
        apply_brightness(c.brightness);
        lv_slider_set_value(slider, brightness, LV_ANIM_OFF);
        settings_save_brightness(brightness);
    }
    if (c.night_from != night_from || c.night_to != night_to || c.night_pct != night_pct || c.night_off != night_off) {
        night_from = c.night_from;  night_to = c.night_to;  night_pct = c.night_pct;
        night_off = c.night_off;
        settings_save_u8("nof", night_off);                 /* ticket 20 */
        settings_save_u8("nfr", night_from);
        settings_save_u8("nto", night_to);
        settings_save_u8("npc", night_pct);
        night_recheck = true;                               /* decide again at the next tick */
        clock_shown = 0;
    }
    if (c.source != source && c.source <= ADSB_SOURCE_BOTH) {
        source = c.source;
        lv_label_set_text_fmt(source_btn_label, "Source: %s", SOURCE_NAMES[source]);
        adsb_set_source(source);
        settings_save_u8("src", source);
    }
    if (c.ogn_unnamed != ogn_unnamed) {
        ogn_unnamed = c.ogn_unnamed;
        ogn_show_unnamed(ogn_unnamed);
        settings_save_u8("ogu", ogn_unnamed);
    }
    if (c.zone != zone_idx) {
        apply_zone(c.zone);
        settings_save_u8("tz", zone_idx);
    }
    if (c.h12 != clock_12h) {
        clock_12h = c.h12;
        clock_shown = 0;
        lv_label_set_text(h12_btn_label, clock_12h ? "12 h" : "24 h");
        settings_save_u8("h12", clock_12h);
    }
    if (c.sweep != sweep_on) {
        sweep_on = c.sweep;
        lv_label_set_text(sweep_btn_label, sweep_on ? "Sweep on" : "Sweep off");
        sweep_update_running();
        settings_save_u8("sweep", sweep_on);
    }
    ESP_LOGI(TAG, "Settings page: applied");
}

void app_main(void)
{
    /* Log levels per tag: Wi-Fi only speaks up for warnings; our own "radar"
     * tag shows its DEBUG lines too (allowed by CONFIG_LOG_MAXIMUM_LEVEL_DEBUG). */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set(TAG, ESP_LOG_DEBUG);

    settings_load();   /* first: read saved settings before building the screen */
    traffic_n = traffic_demo(traffic, TRAFFIC_MAX);  /* fake traffic until ticket 12 */
    centre = find_place(saved_centre);             /* ticket 18: where you left it ... */
    if (centre == NULL) centre = airport_find("EGBB");   /* ... or Birmingham the first time */
    watched = linked ? centre : find_place(saved_watched);   /* Movements: linked, or held elsewhere */
    if (watched == NULL) watched = centre;
    char *save = NULL;                                /* Recent: "KALB,5B2" -> buttons */
    size_t nr = 0;
    for (char *code = strtok_r(saved_recent, ",", &save); code && nr < RECENT_MAX; code = strtok_r(NULL, ",", &save)) {
        const airport_t *r = find_place(code);
        if (r && r != centre) recent[nr++] = r;
    }
    ESP_LOGI(TAG, "Airports: %u in the table", (unsigned)AIRPORT_COUNT);   /* ticket 18 */
    traffic_compute_geometry(traffic, traffic_n, centre->lat, centre->lon);   /* lat/lon -> nm, bearing */
    traffic_sort(traffic, traffic_n);                /* flying first, nearest first  */
    for (size_t i = 0; i < traffic_n; i++) {
        ESP_LOGD(TAG, "%-8s %5.1f nm bearing %03u", traffic[i].callsign, traffic[i].dist_nm, traffic[i].bearing_deg);
    }
    crash_report_check();                            /* any crash since last time? */
    ota_boot_check();                                /* ticket 20: new version on trial? one rolled back? */
    mirror_init();                                   /* ticket 21: before the screen publishes to it */
    mirror_buf = heap_caps_malloc(MIRROR_BUF, MALLOC_CAP_SPIRAM);
    wx = heap_caps_calloc(1, sizeof(weather_t), MALLOC_CAP_SPIRAM);   /* ticket 23 */
    use = heap_caps_calloc(1, sizeof(ru_result_t), MALLOC_CAP_SPIRAM);   /* ticket 24 */
    if (use) use->rwy = -1;
    const char *why = health_last_restart();         /* ticket 20: a watchdog? say so */
    if (why[0]) snprintf(last_crash, sizeof(last_crash), "Last restart: %s", why);
    apply_zone(zone_idx);                            /* saved time zone (UK first time) */
    ui_queue = xQueueCreate(16, sizeof(ui_msg_t));     /* room for 16 messages */
    adsb_queue = xQueueCreate(2, sizeof(adsb_batch_t *));   /* a pointer per batch */
    net_events = xEventGroupCreate();
    assert(ui_queue != NULL);

    /* Display and touch start-up: unchanged from Waveshare's demo. */
    const esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    const esp_lv_adapter_tear_avoid_mode_t tear_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_DEFAULT_RGB;
    const uint8_t frame_buffer_count = esp_lv_adapter_get_required_frame_buffer_count(tear_mode, rotation);

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_touch_handle_t touch_handle = NULL;
    ESP_ERROR_CHECK(waveshare_esp32_s3_rgb_lcd_init(frame_buffer_count, &panel_handle, &touch_handle));
    ESP_ERROR_CHECK(waveshare_rgb_lcd_backlight_on());

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_stack_size = 12 * 1024;
    adapter_config.stack_in_psram = true;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_config));

    esp_lv_adapter_display_config_t disp_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        panel_handle, NULL, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, rotation);
    disp_config.profile.use_psram = true;
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_config);
    assert(disp != NULL);

    if (touch_handle != NULL) {
        esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, touch_handle);
        lv_indev_t *touch = esp_lv_adapter_register_touch(&touch_config);
        assert(touch != NULL);
    }
    ESP_ERROR_CHECK(esp_lv_adapter_start());

    /* Our screen. LVGL runs in its own task, so take the lock before touching it. */
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        build_ui();
        esp_lv_adapter_unlock();
    }
    ESP_LOGI(TAG, "Radar layout shown, range %u nm, brightness %u%%", RANGES_NM[range_idx], brightness);

    wifi_start();      /* after the screen exists, so we can show progress */
#if OTA_TEST_BAD
    xTaskCreate(bad_build_task, "badbuild", 2048, NULL, 5, NULL);   /* ticket 20: the rollback test */
#endif
    adsb_watch(watched);                                          /* ticket 15: arrivals/departures here */
    ogn_watch(centre);                                            /* ticket 18: gliders around the radar */
    adsb_start(net_events, NET_ONLINE, adsb_queue, adsb_where);   /* waits for Wi-Fi by itself */
    routes_start(net_events, NET_ONLINE);                         /* so does this one */
    ogn_start(net_events, NET_ONLINE);                            /* ticket 17: gliders (and the DDB) */
    weather_start(net_events, NET_ONLINE);                        /* ticket 23: METAR and TAF */
    weather_watch(centre);
    adsb_runways_at(centre);                                      /* ticket 24: the runway in use */
    adsb_set_source(source <= ADSB_SOURCE_BOTH ? source : ADSB_SOURCE_BOTH);   /* as saved */
    ogn_show_unnamed(ogn_unnamed);                   /* ticket 19: as saved */
    xTaskCreate(uptime_task, "uptime", 3072, NULL, 5, &uptime_handle);  /* name, stack bytes, priority, handle */
    xTaskCreate(memory_task, "memory", 3072, NULL, 3, NULL);
}
