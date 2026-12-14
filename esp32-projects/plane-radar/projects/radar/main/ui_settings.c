/*
 * Settings: what's saved in NVS, brightness (the backlight is on/off, so
 * a dark sheet dims it), the clock and time zones, night mode, the Settings
 * panel, and the values the settings page (webconfig.c) reads and writes.
 */
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/time.h>

#include "driver/i2c.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui.h"
#include "ogn.h"
#include "waveshare_rgb_lcd_port.h"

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
lv_obj_t *dim_sheet;     /* the black sheet                       */
lv_obj_t *pct_label;     /* shows "70%"                           */
lv_obj_t *wake_catcher;  /* full-screen tap target while screen off */
uint8_t brightness = 100; /* 20..100 percent                       */
uint8_t zone_idx;         /* which time zone, saved as "tz"       */
uint8_t clock_12h;        /* 1 = 12-hour clock, saved as "h12"    */
uint8_t range_idx = 3;    /* index into RANGES_NM (25 nm), saved as "rng" */
uint8_t sweep_on = 1;     /* 1 = sweep turning, saved as "sweep"   */
uint8_t source = ADSB_SOURCE_BOTH;   /* ticket 17: saved as "src"     */
uint8_t ogn_unnamed = 1;  /* ticket 19: show gliders we can't name, "ogu" */
uint8_t night_from = 23, night_to = 6, night_pct = 20;   /* ticket 19: see Night mode */
uint8_t night_off;        /* ticket 20: 1 = screen off at night instead of dim, "nof" */

/* How dark the sheet is. Separate from 'brightness' so night mode can dim
 * the screen without forgetting your daytime setting.                       */
static void set_sheet(uint8_t pct)
{
    lv_obj_set_style_bg_opa(dim_sheet, (lv_opa_t)((100 - pct) * 255 / 100), 0);
}

void apply_brightness(uint8_t pct)     /* your choice, from the slider */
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
uint32_t boot_count;

/* Ticket 18: airports are saved by their code ("EGBB"), never by their place
 * in the table: a new table (tools/make_airports.py) may move them.      */
char saved_centre[8], saved_recent[24];       /* read at boot */
char saved_watched[8];                        /* the Movements airport, "wch" */
uint8_t linked = 1;                           /* 1: Movements follows the centre, "lnk" */
const airport_t *watched;                     /* the airport Movements watches */

/* Ticket 19: "HOME", a place of your own to centre on, set on the settings
 * page (NVS "hla", "hlo": millionths of a degree). Near home is plenty: a
 * ZIP code's middle, never a street address in shared code.              */
static airport_t home_place = { .code = "HOME", .icao = "", .iata = "", .name = "Home", .rank = 2 };
static bool home_set;

/* airport_find(), plus HOME when it's set. Used wherever a code is typed or saved. */
const airport_t *find_place(const char *code)
{
    if (strcasecmp(code, "HOME") == 0) return home_set ? &home_place : NULL;
    return airport_find(code);
}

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
void settings_save_str(const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, key, value);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved %s = %s (%s)", key, value, esp_err_to_name(err));
}

void settings_save_u8(const char *key, uint8_t value)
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
void slider_released_cb(lv_event_t *e)
{
    settings_save_brightness(brightness);
}

void slider_changed_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    apply_brightness((uint8_t)lv_slider_get_value(slider));
}
bool screen_dark;

void wake_cb(lv_event_t *e)
{
    screen_dark = false;
    sweep_update_running();
    lv_obj_add_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);
    backlight_set(true);
}

void screen_off_cb(lv_event_t *e)
{
    screen_dark = true;                                  /* backlight off: stop the sweep */
    sweep_update_running();
    backlight_set(false);
    lv_obj_clear_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);   /* next tap anywhere wakes it */
}

/* A plain full-screen object with no border, padding or rounded corners. */
lv_obj_t *full_screen_layer(lv_obj_t *parent)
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
const zone_t ZONES[] = {
    { "UK",      TZ_UK },
    { "US East", "EST5EDT,M3.2.0,M11.1.0" },
};
lv_obj_t *zone_btn_label;

lv_obj_t *local_label, *zulu_label, *date_label;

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
lv_obj_t *night_label;
static time_t clock_shown;      /* the second currently on screen */

/* Switch time zone: tell the C library, then force the clock to redraw. */
void apply_zone(uint8_t idx)
{
    zone_idx = idx < ZONE_COUNT ? idx : 0;
    setenv("TZ", ZONES[zone_idx].tz, 1);
    tzset();
    clock_shown = 0;
    if (zone_btn_label) lv_label_set_text(zone_btn_label, ZONES[zone_idx].label);
    ESP_LOGI(TAG, "Time zone: %s (%s)", ZONES[zone_idx].label, ZONES[zone_idx].tz);
}

void zone_btn_cb(lv_event_t *e)          /* tap: next zone, remember it */
{
    apply_zone((zone_idx + 1) % ZONE_COUNT);
    settings_save_u8("tz", zone_idx);
}

void local_time_tapped_cb(lv_event_t *e)  /* tap the time: 12 <-> 24 hours */
{
    clock_12h = !clock_12h;
    clock_shown = 0;
    settings_save_u8("h12", clock_12h);
}

/* Called by SNTP (in the network task) each time the clock is set. Log only. */
void time_synced_cb(struct timeval *tv)
{
    struct tm ut;
    gmtime_r(&tv->tv_sec, &ut);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%SZ", &ut);
    ESP_LOGI(TAG, "Network time set: %s", buf);
}

/* LVGL timer, 4 times a second, inside the LVGL task. Redraws once per second. */
void clock_timer_cb(lv_timer_t *t)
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

/* Settings panel: everything from tickets 03-06 that isn't the radar. */
lv_obj_t *settings_panel, *gear_btn, *h12_btn_label, *sweep_btn_label;
void settings_open_cb(lv_event_t *e)  { lv_obj_clear_flag(settings_panel, LV_OBJ_FLAG_HIDDEN); }
void settings_close_cb(lv_event_t *e) { lv_obj_add_flag(settings_panel, LV_OBJ_FLAG_HIDDEN); }
void h12_btn_cb(lv_event_t *e)
{
    local_time_tapped_cb(e);
    lv_label_set_text(h12_btn_label, clock_12h ? "12 h" : "24 h");
}

void sweep_btn_cb(lv_event_t *e)           /* Settings: sweep on / off, remembered */
{
    sweep_on = !sweep_on;
    lv_label_set_text(sweep_btn_label, sweep_on ? "Sweep on" : "Sweep off");
    sweep_update_running();
    settings_save_u8("sweep", sweep_on);
}

/* --- The settings page (ticket 19) ------------------------------------------------
 * webconfig.c runs in the web server's task, so it must not touch the screen.
 * It reads the settings (plain numbers: safe to read from anywhere) and hands
 * back new ones; we keep a copy and post MSG_CONFIG, and the LVGL task applies
 * each change with the very same code the buttons use.                     */
static radar_config_t cfg_pending;

/* Site profiles: where a radar lives, its centre and its clock in one go.
 * The first radar is Birmingham's; Albany and Saratoga are its clones.
 * Ticket 20: and its nights. At home the screen dims 23:00-06:00; at the
 * club (Saratoga) nobody is watching at night: off 22:00-07:00.          */
const site_t SITES[] = {
    { "Birmingham (EGBB, UK time; night dim 23-06)",      "EGBB", 0, 23, 6, 0 },
    { "Albany (KALB, US East; night dim 23-06)",          "KALB", 1, 23, 6, 0 },
    { "Saratoga County club (5B2, US East; off 22-07)",   "5B2",  1, 22, 7, 1 },
};
static portMUX_TYPE cfg_lock = portMUX_INITIALIZER_UNLOCKED;

void config_get(radar_config_t *c)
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

void config_set(const radar_config_t *c)
{
    portENTER_CRITICAL(&cfg_lock);
    cfg_pending = *c;
    portEXIT_CRITICAL(&cfg_lock);
    ui_msg_t m = { .kind = MSG_CONFIG };
    xQueueSend(ui_queue, &m, pdMS_TO_TICKS(100));
}

/* Apply what the settings page sent: only what changed, each the way its
 * button does it (same functions, same NVS keys). Runs in the LVGL task.  */
void config_apply(void)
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
