/*
 * The web mirror's data: once a second, what the screen shows, as JSON.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui.h"
#include "mirror.h"
#include "mirror_json.h"
#include "routes.h"

static const char *TAG = "radar";

/* --- The mirror (ticket 21) ----------------------------------------------------------
 * Once a second the screen task writes down what it is showing, as JSON
 * (mirror_json.c), and hands it to mirror.c, which serves it as /data.json.
 * Here, in the LVGL task, everything is consistent: the same table, centre
 * and selection the radar is drawing at this moment.                    */
char *mirror_buf;                           /* 24 KB, in PSRAM (stage 3: routes and airlines) */
lv_obj_t *routes_info_label;                /* stage 3: Settings, how lookups are going */

void mirror_timer_cb(lv_timer_t *t)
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
