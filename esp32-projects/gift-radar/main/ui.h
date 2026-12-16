/*
 * Mom's Radar · ui.h: what main.c and the parts of the screen (ui_*.c) share.
 *
 * The screen: three windows on the left (640 x 480) and two big buttons
 * down the right (152 wide) naming the other two windows (ui.c):
 *
 *   Weather          ui_home.c    Solihull: clock, today, the next days
 *   Planes           ui_planes.c  the radar for Birmingham (ui_radar.c)
 *   Where's Gary?    ui_gary.c    N40CQ or N177RF: flying now, or the last flight
 *
 * The buttons are the only things that react to a touch (and + / - on
 * Gary's map, the popup's two buttons, a tap at night, a 1-second hold
 * on the Weather clock: analogue, digital, the big clock, and back, and
 * Zoom on the radar). She stays on the window she chose.
 *
 * Only the LVGL task may touch these (the golden rule from lesson 04):
 * other tasks post to ui_queue or adsb_queue, or keep their own data
 * behind a lock (forecast.c, gary.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "lvgl.h"
#include "adsb.h"
#include "airports.h"
#include "traffic.h"
#include "webconfig.h"
#include "vitals.h"

/* ---- main.c: the start, Wi-Fi, the one queue into the screen ---------------- */
#define NET_ONLINE BIT0                         /* in net_events: Wi-Fi has an address */
extern EventGroupHandle_t net_events;
extern char wifi_ssid[33], wifi_pass[64];
extern uint32_t wifi_drops;                     /* connections lost since the start */
extern TaskHandle_t uptime_handle;

typedef enum { MSG_SETUP, MSG_CONFIG, MSG_WIFI } ui_msg_kind_t;

typedef struct {
    ui_msg_kind_t kind;
    char          text[48];     /* MSG_WIFI: what the Wi-Fi is doing, in words */
} ui_msg_t;

extern QueueHandle_t ui_queue;
void screen_wdt_cb(lv_timer_t *t);
void ui_queue_timer_cb(lv_timer_t *t);
void wifi_setup_again(void);                    /* restart into the phone setup, keeping the old Wi-Fi */

/* ---- ui.c: the screen, the two buttons, which window shows ------------------- */
#define SCREEN_W   800
#define SCREEN_H   480
#define WIN_W      640                          /* the windows: x 0..639 */
#define NAV_X      648                          /* the buttons: x 648..799 */
#define NAV_W      152

typedef enum { WIN_WEATHER, WIN_PLANES, WIN_GARY, WIN_COUNT } win_t;
extern win_t win_now;
extern lv_obj_t *radar_win;                     /* the Planes window (the radar's parent) */
extern bool radar_visible;
void build_ui(void);
void win_show(win_t w);
void nav_refresh(void);                         /* the buttons' words again */

/* ---- ui_widgets.c: the look -------------------------------------------------------- */
#define FONT_SMALL (&lv_font_montserrat_16)
#define FONT_PANE  (&lv_font_montserrat_20)
#define FONT_BIG   (&lv_font_montserrat_24)
#define FONT_28    (&lv_font_montserrat_28)
#define FONT_32    (&lv_font_montserrat_32)
#define FONT_40    (&lv_font_montserrat_40)
#define FONT_HUGE  (&lv_font_montserrat_48)
#define C_PANE     lv_color_hex(0x0b1220)
#define C_RADAR    lv_color_hex(0x1f8f5c)
#define C_TEXT     lv_color_white()
#define C_SOFT     lv_color_hex(0xb0bec5)       /* second lines: light grey, still easy to read */
#define C_WEATHER  lv_color_hex(0x1565c0)       /* each window has its own colour, */
#define C_PLANES   lv_color_hex(0x2e7d32)       /* the same on its button          */
#define C_GARY     lv_color_hex(0xe65100)

lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h);   /* no style, no scrolling, no touch */
lv_obj_t *text(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color);
lv_obj_t *text_at(lv_obj_t *parent, int x, int y, int w, const lv_font_t *font, lv_color_t color);
void set_text(lv_obj_t *label, const char *t);  /* only if it changed: no needless redraws */
void button_paint(lv_obj_t *b, lv_color_t c);    /* raised look, in colour c (again to recolour) */
lv_obj_t *big_button(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color,
                     int w, int h, lv_event_cb_t cb, void *user);

/* ---- ui_clock.c: an analogue clock (she likes them), or a digital one -------------- */
#define CLOCK_SECONDS 1                         /* a red second hand */
#define CLOCK_DARK    2                         /* a dark face (at night)  */
#define CLOCK_DIGITAL 4                         /* "3:42 pm" in big figures instead */
lv_obj_t *clock_face_create(lv_obj_t *parent, int x, int y, int size, uint8_t flags);
void clock_face_tick(lv_obj_t *face);           /* call when the second changes */
void clock_face_digital(lv_obj_t *face, bool on);
bool clock_face_is_digital(lv_obj_t *face);
LV_FONT_DECLARE(font_clock_56);                 /* font_clock_56.c: the digital figures */

/* ---- ui_settings.c: saved settings, brightness, the clock, night ------------------- */
extern uint8_t brightness;                      /* 20..100 % */
extern uint8_t clock_12h;
extern uint8_t home_digital;                    /* the Weather clock is digital (a tap swaps it) */
void home_digital_save(uint8_t on);
void range_next(void);                          /* the next radar range (15, 25, 50 nm), saved */
extern uint8_t range_idx;
extern uint8_t sweep_on;
extern uint8_t night_from, night_to, night_pct;
extern uint32_t boot_count;
void settings_load(void);

extern lv_obj_t *dim_sheet;
void apply_brightness(uint8_t pct);
lv_obj_t *full_screen_layer(lv_obj_t *parent);
void time_synced_cb(struct timeval *tv);
bool clock_set(void);                           /* the network clock has answered */
void clock_timer_cb(lv_timer_t *t);             /* 4x a second: clocks, night */
void fmt_time(char *out, size_t len, const struct tm *t);   /* "7:15 pm" or "19:15" */
const char *part_of_day(int hour);             /* "Morning", "Afternoon", "Evening", "Night" */
void new_york(time_t utc, struct tm *out);      /* the time in New York, whatever TZ says */
extern const char *const MONTHS[12];            /* "January" ... */
extern const char *const DAYS[7];               /* "Sunday" ... (tm_wday) */

/* Night: a big clock over everything, dimmed; a tap wakes it for 5 minutes. */
extern bool night_now;                          /* it's night, and the night clock shows */
extern bool big_clock;                          /* the same clock by day, not dimmed (Weather's 3rd look) */
void big_clock_show(void);                      /* cover the screen with it; a 1 s hold goes back */
void night_build(void);
void night_wake(void);                          /* the windows again (night: for 5 minutes); ends big_clock */

/* The settings page (webconfig.c): read, change, apply. */
void config_get(moms_config_t *c);
void config_set(const moms_config_t *c);
void config_apply(void);

LV_FONT_DECLARE(font_height_16);                /* font_height_16.c: the heights, with solid arrows */
#define ARROW_UP    "\xE2\x96\xB2"             /* U+25B2, in font_height_16 only */
#define ARROW_DOWN  "\xE2\x96\xBC"             /* U+25BC */
#define ARROW_LEVEL "\xE2\x96\xB6"             /* U+25B6 */

/* ---- ui_radar.c: the radar --------------------------------------------------------- */
#define RADAR_SIZE 480                          /* the canvas, 480 x 480 */
#define RADAR_CX   240
#define RADAR_CY   240
#define RADAR_R    230
#define SWEEP_FRAME_MS  80
#define MOTION_TICK_MS 100
#define DECLUTTER_MS  3000

extern const uint8_t RANGES_NM[3];
#define RANGE_COUNT (sizeof(RANGES_NM) / sizeof(RANGES_NM[0]))
extern const airport_t *centre;                 /* always Birmingham */
extern lv_obj_t *radar_canvas;
extern lv_color_t *radar_buf;
extern lv_timer_t *sweep_timer;
void radar_draw_background(void);
void refr_monitor_cb(lv_disp_drv_t *drv, uint32_t ms, uint32_t px);
void sweep_update_running(void);
void sweep_create(void);
void sweep_timer_cb(lv_timer_t *t);
void show_range(void);

extern aircraft_t traffic[TRAFFIC_MAX];
extern size_t traffic_n;
extern int64_t fix_us;
void trails_update(int64_t now);
void blips_create(void);
void blips_assign(void);
void blips_place(void);
void motion_timer_cb(lv_timer_t *t);
void declutter_timer_cb(lv_timer_t *t);

extern lv_obj_t *rwy_obj;
void runways_create(void);

/* ---- ui_planes.c: the Planes window: live data in, the side ------------------------- */
extern QueueHandle_t adsb_queue;
void planes_build(lv_obj_t *win);
void adsb_where(double *lat, double *lon, unsigned *range_nm);
void adsb_timer_cb(lv_timer_t *t);
void plane_label(const aircraft_t *a, char *out, size_t len);   /* "Ryanair", or the callsign */
void plane_type(const aircraft_t *a, char *out, size_t len);    /* "A380", "737 MAX 8"; "" if unknown */
void status_vitals(vitals_t *v);                /* each feed: when it last delivered */

/* ---- ui_home.c: the Weather window ---------------------------------------------------- */
void home_build(lv_obj_t *win);
void home_timer_cb(lv_timer_t *t);              /* once a second */

/* ---- ui_gary.c: the Where's Gary? window and the popup ------------------------------ */
void gary_build(lv_obj_t *win);
void gary_timer_cb(lv_timer_t *t);              /* once a second */
void gary_shown(void);                          /* the window opened: the whole flight again */
void gary_popup_build(void);
const char *gary_nav_text(void);                /* "Gary's in the air", "Gary flew today"... */

/* ---- ui_system.c: updates on trial, crash reports, Wi-Fi help, vitals ----------------- */
#define OTA_TEST_BAD 0                          /* 1: a deliberately broken build (see ui_system.c) */
extern bool on_trial;
extern char update_note[96];
extern char last_crash[96];
extern bool setup_mode;
void memory_task(void *arg);
void ota_boot_check(void);
void ota_trial_cb(lv_timer_t *t);
void bad_build_task(void *arg);
void crash_report_check(void);
void setup_panel_show(void);
void offline_build(void);                       /* "No internet" and the Wi-Fi help */
void offline_timer_cb(lv_timer_t *t);
void offline_wifi_text(const char *t);
void vitals_timer_cb(lv_timer_t *t);
