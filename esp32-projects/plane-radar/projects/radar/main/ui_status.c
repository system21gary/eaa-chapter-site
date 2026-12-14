/*
 * Live data in: each adsb.fi/OGN batch, ADS-B/OGN/Both, and the banner that
 * says plainly when something is wrong; each feed's health for /health.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "ui.h"
#include "routes.h"
#include "ogn.h"
#include "portal.h"
#include "waveshare_rgb_lcd_port.h"

static const char *TAG = "radar";

/* --- Live traffic ------------------------------------------------------------------
 * adsb.c fetches in its own task and posts finished batches to adsb_queue.
 * Each batch replaces the traffic table; the demo traffic shows only until
 * the first batch arrives. Your selection follows the aircraft (by its hex
 * code), not its row number, because the order changes every 5 s.          */
QueueHandle_t adsb_queue;
#define STALE_S 15                         /* spec: STALE after 15 s without data */
static int64_t last_data_us;               /* when the last live batch arrived (0 = demo) */
lv_obj_t *adsb_info_label;          /* Settings: details of the last fetch */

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
lv_obj_t *banner;
char banner_text[64];
bool banner_warn;                           /* ticket 21: the mirror shows it the same colour */
static int64_t ogn_lost_us;                        /* when OGN went quiet (0 = connected) */

void banner_create(void)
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
void adsb_where(double *lat, double *lon, unsigned *range_nm)
{
    *lat = centre->lat;
    *lon = centre->lon;
    *range_nm = RANGES_NM[range_idx];
}

static void ogn_info_show(void);                   /* with the Source button, below */

/* Runs in the LVGL task: take a batch from the queue (if any). */
void adsb_timer_cb(lv_timer_t *t)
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
const char *SOURCE_NAMES[] = { "ADS-B", "OGN", "Both" };
lv_obj_t *source_btn_label, *ogn_info_label;
lv_obj_t *slider;                           /* ticket 19: the page can move it too */

void source_btn_cb(lv_event_t *e)          /* tap: next source, remembered */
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
void debug_open_cb(lv_event_t *e) { lv_obj_clear_flag(debug_panel, LV_OBJ_FLAG_HIDDEN); }

void wifi_setup_tap_cb(lv_event_t *e)        /* a tap only explains */
{
    ESP_LOGI(TAG, "Hold the Wi-Fi setup button for a second to set up Wi-Fi again");
}

/* Ticket 19: hold "Wi-Fi setup" to forget the Wi-Fi and restart into setup.
 * A hold, not a tap: it shouldn't happen by accident.                     */
void wifi_setup_held_cb(lv_event_t *e)
{
    ESP_LOGW(TAG, "Wi-Fi setup requested: forgetting \"%s\" and restarting", wifi_ssid);
    wifi_creds_forget();
    esp_restart();
}

/* --- The feeds, for the board's vitals (version 1.0) -----------------------------
 * When each source last delivered, for /health (ui_system.c, vitals.c). A
 * feed that quietly stopped shows as an age that keeps growing.            */
void status_vitals(vitals_t *v)
{
    int64_t now = esp_timer_get_time();
    v->n_feeds = 0;

    vitals_feed_t *f = &v->feeds[v->n_feeds++];             /* the traffic batches (adsb.c) */
    unsigned age = last_data_us ? (unsigned)((now - last_data_us) / 1000000) : 0;
    *f = (vitals_feed_t){ .name = "Traffic", .age_s = last_data_us ? (int32_t)age : -1,
                          .state = last_data_us == 0 ? "waiting" : age > STALE_S ? "stale" : SOURCE_NAMES[source] };

    ogn_status_t og;                                         /* gliders (ogn.c) */
    ogn_status(&og);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "OGN", .ok = og.lines,
                          .age_s = og.connected ? 0 : ogn_lost_us ? (int32_t)((now - ogn_lost_us) / 1000000) : -1,
                          .state = source == ADSB_SOURCE_ADSB ? "off" : og.connected ? "connected" : "not connected" };

    weather_stats_t ws;                                      /* METAR, TAF, AWOS (weather.c) */
    weather_stats(&ws);
    f = &v->feeds[v->n_feeds++];
    bool have = wx && wx->have && wx->fetched_us;
    *f = (vitals_feed_t){ .name = "Weather", .ok = ws.asked - ws.failed, .failed = ws.failed,
                          .age_s = have ? (int32_t)((now - wx->fetched_us) / 1000000) : -1,
                          .state = !wx ? "no memory" : wx->have ? (wx->awos ? "the airport's AWOS" : "METAR")
                                 : wx->none_near ? "none nearby" : "waiting" };

    routes_stats_t rs;                                       /* routes and airlines (routes.c) */
    routes_stats(&rs);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Routes", .age_s = -1, .ok = rs.found + rs.unknown, .failed = rs.failed,
                          .state = rs.asked ? "asked as needed" : "nothing asked yet" };
}
