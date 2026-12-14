/*
 * ui.h: what main.c and the parts of the screen (ui_*.c) share.
 *
 * Grouped by the file that owns each thing. Only the LVGL task may touch
 * these (the golden rule from lesson 04): other tasks post to ui_queue or
 * adsb_queue, or call a module's own functions (adsb.c, weather.c, ...).
 *
 * To make a smaller radar from this one, start here: drop a part's group
 * and its file, then follow the compiler to the few places that call it
 * (mostly build_ui() in ui.c and adsb_timer_cb() in ui_status.c).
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
#include "weather.h"
#include "webconfig.h"
#include "vitals.h"

/* ---- main.c: the start, Wi-Fi, the one queue into the screen ---------------- */
#define NET_ONLINE BIT0                         /* in net_events: Wi-Fi has an address */
extern EventGroupHandle_t net_events;
extern lv_obj_t *wifi_label;
extern char wifi_ssid[33], wifi_pass[64];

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

extern QueueHandle_t ui_queue;
extern lv_obj_t *uptime_label;
extern lv_obj_t *mem_label;
extern TaskHandle_t uptime_handle;
extern uint32_t wifi_drops;                     /* connections lost since the start */
void screen_wdt_cb(lv_timer_t *t);
void ui_queue_timer_cb(lv_timer_t *t);

/* ---- ui.c: builds the screen; the tabs ---------------------------------------- */
void build_ui(void);

/* ---- ui_widgets.c: the look ---------------------------------------------------- */
#define FONT_PANE  (&lv_font_montserrat_20)    /* 20 px: small panes, still >= 18 px */
#define FONT_BIG   (&lv_font_montserrat_24)
#define C_PANE     lv_color_hex(0x0b1220)
#define C_RADAR    lv_color_hex(0x1f8f5c)

lv_obj_t *pane(int x, int y, int w, int h);
lv_obj_t *text(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color);
lv_obj_t *button(lv_obj_t *parent, const char *t, int w, int h, lv_event_cb_t cb, lv_obj_t **label_out);
lv_obj_t *flex_row(lv_obj_t *parent);
void list_styles_init(void);
lv_obj_t *list_row(lv_obj_t *parent);
lv_obj_t *cell(lv_obj_t *row, const char *t, int w, lv_text_align_t align, lv_color_t color);

/* ---- ui_settings.c: saved settings, brightness, the clock, night mode ---------- */
/* The settings themselves (NVS keys in settings_load()). */
extern uint8_t brightness;
extern uint8_t zone_idx;
extern uint8_t clock_12h;
extern uint8_t range_idx;
extern uint8_t sweep_on;
extern uint8_t source;
extern uint8_t ogn_unnamed;
extern uint8_t night_from, night_to, night_pct;
extern uint8_t night_off;
extern uint32_t boot_count;
extern char saved_centre[8], saved_recent[24];
extern char saved_watched[8];
extern uint8_t linked;
extern const airport_t *watched;
const airport_t *find_place(const char *code);
void settings_load(void);
void settings_save_str(const char *key, const char *value);
void settings_save_u8(const char *key, uint8_t value);

/* Brightness and Screen off. */
extern lv_obj_t *dim_sheet;
extern lv_obj_t *pct_label;
extern lv_obj_t *wake_catcher;
extern bool screen_dark;
void apply_brightness(uint8_t pct);
void slider_released_cb(lv_event_t *e);
void slider_changed_cb(lv_event_t *e);
void wake_cb(lv_event_t *e);
void screen_off_cb(lv_event_t *e);
lv_obj_t *full_screen_layer(lv_obj_t *parent);

/* The clock: UK or US East, 12 or 24 hours. */
typedef struct { const char *label; const char *tz; } zone_t;
extern const zone_t ZONES[2];
#define ZONE_COUNT (sizeof(ZONES) / sizeof(ZONES[0]))
extern lv_obj_t *zone_btn_label;
extern lv_obj_t *local_label, *zulu_label, *date_label;
extern lv_obj_t *night_label;
void apply_zone(uint8_t idx);
void zone_btn_cb(lv_event_t *e);
void local_time_tapped_cb(lv_event_t *e);
void time_synced_cb(struct timeval *tv);
void clock_timer_cb(lv_timer_t *t);

/* The Settings panel (the gear). */
extern lv_obj_t *settings_panel, *gear_btn, *h12_btn_label, *sweep_btn_label;
void settings_open_cb(lv_event_t *e);
void settings_close_cb(lv_event_t *e);
void h12_btn_cb(lv_event_t *e);
void sweep_btn_cb(lv_event_t *e);

/* The settings page (webconfig.c): site profiles, read, change, apply. */
typedef struct { const char *label; const char *code; uint8_t zone, night_from, night_to, night_off; } site_t;
extern const site_t SITES[3];
#define SITE_COUNT (sizeof(SITES) / sizeof(SITES[0]))
void config_get(radar_config_t *c);
void config_set(const radar_config_t *c);
void config_apply(void);

/* ---- ui_radar.c: the radar --------------------------------------------------------- */
#define RADAR_SIZE 480                          /* the canvas, 480 x 480 */
#define RADAR_CX   240
#define RADAR_CY   240
#define RADAR_R    230                          /* outer ring: d = 460, as the spec says */
#define SWEEP_FRAME_MS  80
#define MOTION_TICK_MS 100                      /* aircraft glide: see motion_timer_cb() */
#define DECLUTTER_MS  3000                      /* labels that overlap take turns */
#define WIND_FROM_SOUTH(d) ((d) > 90 && (d) < 270)   /* the wind text goes above the runways */

extern const uint8_t RANGES_NM[6];
#define RANGE_COUNT (sizeof(RANGES_NM) / sizeof(RANGES_NM[0]))
extern lv_obj_t *range_btn_label;
extern const airport_t *centre;
extern lv_obj_t *radar_canvas;
extern lv_color_t *radar_buf;
extern lv_timer_t *sweep_timer;
void radar_draw_background(void);
void refr_monitor_cb(lv_disp_drv_t *drv, uint32_t ms, uint32_t px);
void sweep_update_running(void);
void sweep_create(void);
void sweep_timer_cb(lv_timer_t *t);
void show_range(void);
void range_btn_cb(lv_event_t *e);

/* The aircraft. */
extern aircraft_t traffic[TRAFFIC_MAX];
extern size_t traffic_n;
extern int selected;                            /* index into traffic, or -1 */
extern int64_t fix_us;                          /* when the positions were fixed */
lv_color_t altitude_color(const aircraft_t *a);
void trails_update(int64_t now);
void blips_create(void);
void blips_assign(void);
void blips_place(void);
void blips_highlight(void);
void motion_timer_cb(lv_timer_t *t);
void declutter_timer_cb(lv_timer_t *t);

/* The runways, the wind arrow and the runway in use, drawn on the radar. */
extern lv_obj_t *rwy_obj;
extern int wx_arrow_deg;                        /* where the wind comes from; -1: none */
extern char wx_arrow_text[16];
extern bool wx_arrow_dim;
extern int wx_fav;                              /* the favoured runway; -1: none */
extern ru_result_t *use;                        /* the latest runway-in-use answer */
extern int use_rwy;
extern uint8_t use_end;
extern char use_names[16];
extern bool use_tail;
void runways_create(void);

/* ---- ui_flights.c: the Flights tab, the detail pane, the full page --------------- */
extern lv_style_t style_row, style_cell;
extern lv_obj_t *list_rows, *count_label;
extern lv_obj_t *tab_flights, *tab_moves, *flights_view, *moves_view;
extern lv_obj_t *tab_wx, *wx_view;
extern lv_obj_t *d_call, *d_reg, *d_alt, *d_speed, *d_route, *d_where, *d_hint;
extern lv_obj_t *d_desc, *d_from, *d_to;
void list_show(void);
void detail_show(void);
void detail_tapped_cb(lv_event_t *e);
void select_aircraft(int idx);
void full_page_create(void);

/* ---- ui_movements.c: the Movements tab -------------------------------------------- */
extern mv_arriving_t mv_arr[MV_ARRIVING_MAX];
extern mv_event_t mv_ev[MV_LOG_MAX];
extern mv_departing_t mv_dep[MV_DEPARTING_MAX];
extern size_t mv_dep_n;
extern size_t mv_arr_n, mv_ev_n;
extern bool mv_live, mv_clock;
void moves_show(void);

/* ---- ui_wx.c: the Wx tab, the chip, the arrow, the runway in use ---------------- */
extern weather_t *wx;
extern lv_obj_t *weather_info_label;
void wx_show(void);
void wx_chip_show(void);
void wx_radar_update(void);
void use_radar_update(void);
void use_take(const adsb_batch_t *b);
void weather_timer_cb(lv_timer_t *t);

/* ---- ui_picker.c: choosing the airport ---------------------------------------------- */
#define RECENT_MAX 4
extern lv_obj_t *centre_chip;
extern const airport_t *recent[RECENT_MAX];
void centre_set(const airport_t *a);
void watched_set(const airport_t *a);
void build_picker(void);

/* ---- ui_status.c: live data in, the banner ---------------------------------------- */
extern QueueHandle_t adsb_queue;
extern lv_obj_t *adsb_info_label;
extern lv_obj_t *banner;
extern char banner_text[64];
extern bool banner_warn;
extern const char *SOURCE_NAMES[3];
extern lv_obj_t *source_btn_label, *ogn_info_label;
extern lv_obj_t *slider;
void banner_create(void);
void adsb_where(double *lat, double *lon, unsigned *range_nm);
void adsb_timer_cb(lv_timer_t *t);
void source_btn_cb(lv_event_t *e);
void debug_open_cb(lv_event_t *e);
void wifi_setup_tap_cb(lv_event_t *e);
void wifi_setup_held_cb(lv_event_t *e);
void status_vitals(vitals_t *v);                /* each feed: when it last delivered */

/* ---- ui_system.c: memory, updates on trial, crash reports, Wi-Fi setup ------------- */
#define OTA_TEST_BAD 0                          /* 1: a deliberately broken build (see ui_system.c) */
extern bool on_trial;
extern char update_note[96];
extern lv_obj_t *version_label;
extern lv_obj_t *debug_panel;
extern char last_crash[96];
extern lv_obj_t *crash_label;
extern bool setup_mode;
void memory_task(void *arg);
void ota_boot_check(void);
void ota_trial_cb(lv_timer_t *t);
void bad_build_task(void *arg);
void crash_report_check(void);
void crash_label_tapped_cb(lv_event_t *e);
void build_debug_panel(void);
void setup_panel_show(void);
void vitals_timer_cb(lv_timer_t *t);            /* the board's vitals, every 10 s */

/* ---- ui_mirror.c: the web mirror's data ---------------------------------------------- */
#define MIRROR_BUF (24 * 1024)
extern char *mirror_buf;
extern lv_obj_t *routes_info_label;
void mirror_timer_cb(lv_timer_t *t);
