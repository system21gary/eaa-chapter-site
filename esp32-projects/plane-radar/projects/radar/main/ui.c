/*
 * The screen: build_ui() lays out every part once at start, and the
 * three tabs on the right (Flights, Movements, Wx).
 */
#include <inttypes.h>
#include <stdio.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui.h"
#include "routes.h"

static const char *TAG = "radar";

/* Tabs: Flights (the list), Movements, or Wx (ticket 23: the weather). */
typedef enum { TAB_FLIGHTS, TAB_MOVES, TAB_WX } tab_id_t;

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

/* Build the screen. Runs once, with the LVGL lock held. */
void build_ui(void)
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
    lv_timer_create(vitals_timer_cb, 10000, NULL);   /* 1.0: how the board is doing, for /health */
    lv_timer_create(motion_timer_cb, MOTION_TICK_MS, NULL);   /* gliding: 3 blips every 100 ms */
    lv_timer_create(declutter_timer_cb, DECLUTTER_MS, NULL);  /* crowded labels take turns */
}
