/*
 * The weather: the Wx tab, the chip's colour, the wind arrow, and the
 * runway in use.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ui.h"

/* --- The weather (ticket 23) ---------------------------------------------------------
 * weather.c fetches the METAR and TAF for the radar's centre in the
 * background; here, in the LVGL task, we take a copy when there's a new one
 * (weather_version) and show it on the Wx tab. Like Movements, the tab is
 * rebuilt only when it's showing. Once a minute the age is brought up to date.
 * The corner chip's edge takes the flight category's colour: green VFR,
 * blue MVFR, red IFR, magenta LIFR (aviationweather.gov's colours).      */
#define WX_OLD_S       (90 * 60)                   /* a METAR this old: amber, "old"   */
#define WX_CROSS_WARN  15                          /* knots: crosswind (gusts too) in amber */
weather_t *wx;                              /* in PSRAM: about 1.4 KB  */
static lv_obj_t *wx_age_label;                     /* "17:50Z, 12 min ago" on the Wx tab */
lv_obj_t *weather_info_label;               /* Settings: how it's going */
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

void wx_chip_show(void)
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
void use_radar_update(void)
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

void use_take(const adsb_batch_t *b)
{
    if (use == NULL || !b->use_ready) return;
    *use = b->use;                                     /* a copy: the batch is freed next */
    use_radar_update();
    use_tab_update();
}

/* Stage 3: the arrow and the favoured runway, from the weather we have. */
void wx_radar_update(void)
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
void wx_show(void)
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
void weather_timer_cb(lv_timer_t *t)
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
