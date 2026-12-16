/*
 * Mom's Radar · the screen: three windows and two big buttons that go to
 * the other two. build_ui() lays everything out once, at the start.
 *
 * No button for the window she's already on: the two buttons always name
 * the OTHER two windows, in the usual order (Weather, Planes, Where's
 * Gary?), each in its window's colour. On Weather they say Planes and
 * Where's Gary?; on Planes, Weather and Where's Gary?; and so on. The
 * Where's Gary? button's words say how he is: "Gary's in the air", "Gary
 * flew today" or "Gary isn't flying today" (gary_nav_text); it always
 * opens the window, live or with his last flight. She
 * stays on the window she chose until she presses a button (or answers
 * yes to "Gary is flying!"). Every start, it opens on Weather.
 */
#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui.h"

static const char *TAG = "moms";

win_t win_now = WIN_WEATHER;
lv_obj_t *radar_win;
bool radar_visible;
#define NAV_N 2                                  /* buttons: the two other windows */
#define NAV_H 236
static lv_obj_t *wins[WIN_COUNT], *navs[NAV_N];
static win_t nav_to[NAV_N];                      /* where each button goes now */
static const char *const NAV_TEXT[WIN_COUNT] = { "Time\nand\nWeather", "Planes", "Where's\nGary?" };
static lv_color_t nav_color(win_t w) { return w == WIN_WEATHER ? C_WEATHER : w == WIN_PLANES ? C_PLANES : C_GARY; }
static const char *nav_text(win_t w) { return w == WIN_GARY ? gary_nav_text() : NAV_TEXT[w]; }

/* The buttons' words again (Gary's change as he takes off and lands);
 * only what changed is redrawn. */
void nav_refresh(void)
{
    for (int k = 0; k < NAV_N; k++)
        if (navs[k]) set_text(lv_obj_get_child(navs[k], -1), nav_text(nav_to[k]));
}

void win_show(win_t w)
{
    if (w >= WIN_COUNT) return;
    int k = 0;
    for (int i = 0; i < WIN_COUNT; i++) {
        if (i == (int)w) { lv_obj_clear_flag(wins[i], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_add_flag(wins[i], LV_OBJ_FLAG_HIDDEN);
        nav_to[k] = (win_t)i;                        /* the other two, in order */
        button_paint(navs[k], nav_color(i));
        k++;
    }
    nav_refresh();
    if (w != win_now) ESP_LOGI(TAG, "Window: %s", NAV_TEXT[w]);
    if (w == WIN_GARY && w != win_now) gary_shown();
    win_now = w;
    radar_visible = w == WIN_PLANES;
    sweep_update_running();                          /* the sweep turns only where it's seen */
    if (radar_visible) blips_place();                /* catch up with where everyone is */
}

static void nav_cb(lv_event_t *e) { win_show(nav_to[(intptr_t)lv_event_get_user_data(e)]); }

void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < WIN_COUNT; i++) wins[i] = plain(scr, 0, 0, WIN_W, SCREEN_H);
    radar_win = wins[WIN_PLANES];

    /* ---- Weather ---- */
    home_build(wins[WIN_WEATHER]);

    /* ---- Planes: the radar (1.0), a canvas whose pixels live in PSRAM ---- */
    radar_buf = heap_caps_malloc(LV_CANVAS_BUF_SIZE_TRUE_COLOR(RADAR_SIZE, RADAR_SIZE), MALLOC_CAP_SPIRAM);
    if (radar_buf) {
        radar_canvas = lv_canvas_create(radar_win);
        lv_canvas_set_buffer(radar_canvas, radar_buf, RADAR_SIZE, RADAR_SIZE, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(radar_canvas, 0, 0);
    } else {
        ESP_LOGE(TAG, "No PSRAM for the radar canvas");
    }
    sweep_create();
    sweep_timer = lv_timer_create(sweep_timer_cb, SWEEP_FRAME_MS, NULL);
    lv_disp_get_default()->driver->monitor_cb = refr_monitor_cb;
    blips_create();
    runways_create();
    planes_build(radar_win);
    radar_draw_background();

    /* ---- Where's Gary? ---- */
    gary_build(wins[WIN_GARY]);

    /* ---- The two buttons (words and colours set by win_show) ---- */
    for (int i = 0; i < NAV_N; i++) {
        navs[i] = big_button(scr, "", FONT_32, C_GARY, NAV_W, NAV_H, nav_cb, (void *)(intptr_t)i);
        lv_obj_set_pos(navs[i], NAV_X, i * (SCREEN_H - NAV_H));
    }

    offline_build();                                 /* "No internet": over the windows, under the rest */

    /* ---- The top layer: the night clock, the question, then the dimming sheet ---- */
    night_build();
    gary_popup_build();
    dim_sheet = full_screen_layer(lv_layer_top());
    lv_obj_clear_flag(dim_sheet, LV_OBJ_FLAG_CLICKABLE);
    apply_brightness(brightness);

    win_show(WIN_WEATHER);

    lv_timer_create(ui_queue_timer_cb, 100, NULL);   /* the queue from other tasks */
    lv_timer_create(screen_wdt_cb, 1000, NULL);      /* ticket 20: the screen task is alive */
    if (on_trial) lv_timer_create(ota_trial_cb, 1000, NULL);
    lv_timer_create(clock_timer_cb, 250, NULL);      /* the night clock */
    lv_timer_create(home_timer_cb, 250, NULL);       /* the Weather window: clock, forecast */
    lv_timer_create(gary_timer_cb, 1000, NULL);      /* Where's Gary? and the question */
    lv_timer_create(adsb_timer_cb, 200, NULL);       /* live traffic */
    lv_timer_create(offline_timer_cb, 1000, NULL);
    lv_timer_create(vitals_timer_cb, 10000, NULL);   /* /health */
    lv_timer_create(motion_timer_cb, MOTION_TICK_MS, NULL);
    lv_timer_create(declutter_timer_cb, DECLUTTER_MS, NULL);
}
