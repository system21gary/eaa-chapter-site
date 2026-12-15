/*
 * Gift Radar · the Planes window: the radar (ui_radar.c) on the left, and a
 * narrow side that says in words what it shows. Also here: each adsb.fi
 * batch coming in, Birmingham's METAR for the wind arrow and the runway in
 * use, and the airline names on the labels. From 1.0's ui_status.c and
 * ui_wx.c, without the lists, the tabs and the banner.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "forecast.h"
#include "gary.h"
#include "ui.h"

static const char *TAG = "planes";

QueueHandle_t adsb_queue;
weather_t *wx;
#define STALE_S 15                         /* no new data for 15 s: say so */
#define DROP_S  60                         /* a minute: clear the radar rather than show old planes */
#define WX_OLD_S (90 * 60)                 /* a METAR this old: the wind arrow goes faint (1.0) */
static int64_t last_data_us;
static uint32_t batches;
static lv_obj_t *count_label, *count_word, *reach_label, *note_label;

/* --- Airline names ------------------------------------------------------------------
 * "Ryanair" means more than "RYR4TK". The first three letters of an airline's
 * callsign are its ICAO code: these are the ones seen most at Birmingham. */
static const struct { char code[4]; const char *name; } AIRLINES[] = {
    { "RYR", "Ryanair" }, { "RUK", "Ryanair" }, { "EZY", "easyJet" }, { "EJU", "easyJet" }, { "EZS", "easyJet" },
    { "BAW", "British Airways" }, { "EFW", "British Airways" }, { "CFE", "BA CityFlyer" }, { "SHT", "British Airways" },
    { "EXS", "Jet2" }, { "TOM", "TUI" }, { "LOG", "Loganair" }, { "EIN", "Aer Lingus" }, { "EAI", "Aer Lingus" },
    { "KLM", "KLM" }, { "KLC", "KLM" }, { "AFR", "Air France" }, { "DLH", "Lufthansa" }, { "UAE", "Emirates" },
    { "QTR", "Qatar Airways" }, { "THY", "Turkish" }, { "VLG", "Vueling" }, { "WZZ", "Wizz Air" }, { "WUK", "Wizz Air" },
    { "AUR", "Aurigny" }, { "BCI", "Blue Islands" }, { "SAS", "SAS" }, { "FIN", "Finnair" }, { "SWR", "Swiss" },
    { "AUA", "Austrian" }, { "TAP", "TAP Portugal" }, { "IBE", "Iberia" }, { "ICE", "Icelandair" },
    { "PGT", "Pegasus" }, { "SXS", "SunExpress" }, { "AIC", "Air India" }, { "PIA", "PIA" }, { "ETD", "Etihad" },
    { "VIR", "Virgin" }, { "ENT", "Enter Air" }, { "UKP", "Police" }, { "HLE", "Air Ambulance" },
    { "RRR", "RAF" }, { "DHK", "DHL" }, { "BCS", "DHL" }, { "UPS", "UPS" }, { "FDX", "FedEx" }, { "NPT", "West Atlantic" },
};

void plane_label(const aircraft_t *a, char *out, size_t len)
{
    const char *c = a->callsign;
    bool airline = strlen(c) >= 4 && c[0] >= 'A' && c[0] <= 'Z' && c[1] >= 'A' && c[1] <= 'Z'
                   && c[2] >= 'A' && c[2] <= 'Z' && c[3] >= '0' && c[3] <= '9';
    for (size_t i = 0; airline && i < sizeof(AIRLINES) / sizeof(AIRLINES[0]); i++) {
        if (strncmp(c, AIRLINES[i].code, 3) == 0) { strlcpy(out, AIRLINES[i].name, len); return; }
    }
    strlcpy(out, c[0] ? c : (a->reg[0] && !a->blocked ? a->reg : "Plane"), len);
}

/* --- The side of the window ------------------------------------------------------- */
void planes_build(lv_obj_t *win)
{
    lv_obj_t *side = plain(win, 484, 0, WIN_W - 484, SCREEN_H);
    lv_obj_t *where = text_at(side, 0, 8, WIN_W - 484, FONT_BIG, C_TEXT);
    lv_label_set_text(where, "Planes\nnear\nBirming-\nham\nAirport");
    count_label = text_at(side, 0, 160, WIN_W - 484, FONT_HUGE, lv_palette_lighten(LV_PALETTE_GREEN, 2));
    count_word = text_at(side, 0, 214, WIN_W - 484, FONT_BIG, C_TEXT);
    reach_label = text_at(side, 0, 270, WIN_W - 484, FONT_PANE, C_SOFT);
    note_label = text_at(side, 0, 360, WIN_W - 484, FONT_PANE, lv_palette_main(LV_PALETTE_AMBER));
}

static void side_show(void)
{
    char buf[48];
    unsigned age = last_data_us ? (unsigned)((esp_timer_get_time() - last_data_us) / 1000000) : 0;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    unsigned nm = RANGES_NM[range_idx], in = 0;
    for (size_t i = 0; i < traffic_n; i++) if (!traffic[i].on_ground && traffic[i].dist_nm <= nm) in++;
    if (last_data_us == 0) {
        set_text(count_label, "");
        set_text(count_word, "");
    } else {
        snprintf(buf, sizeof(buf), "%u", in);
        set_text(count_label, buf);
        set_text(count_word, in == 1 ? "plane\nflying" : "planes\nflying");
    }
    snprintf(buf, sizeof(buf), "within\n%u miles", (unsigned)lroundf(nm * 1.15078f));
    set_text(reach_label, buf);
    const char *note = "";
    if (!online) note = "Waiting for the internet";
    else if (last_data_us == 0) note = "Looking for planes...";
    else if (age > STALE_S) note = "Waiting for news of the planes";
    set_text(note_label, note);
}

/* Called by the adsb task: where to look. */
void adsb_where(double *lat, double *lon, unsigned *range_nm)
{
    *lat = centre->lat;
    *lon = centre->lon;
    *range_nm = RANGES_NM[range_idx];
}

/* --- The runway in use and the wind on the radar (1.0, tickets 23-24) ---------------- */
static float use_head_kt(void)
{
    if (use == NULL || use->rwy < 0 || strcmp(use->code, centre->code) != 0) return NAN;
    if (wx == NULL || !wx->have || strcmp(wx->code, centre->code) != 0 || wx->r.wspd <= 0 || wx->r.wdir < 0) return NAN;
    return wx->r.wspd * cosf((wx->r.wdir - use->hdg) * (float)M_PI / 180.0f);
}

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
    use_rwy = r;
    use_end = e;
    use_tail = tail;
    strlcpy(use_names, nm, sizeof(use_names));
    if (rwy_obj) lv_obj_invalidate(rwy_obj);
}

static void wx_radar_update(void)
{
    use_radar_update();
    int fav = -1, deg = -1;
    char txt[16] = "";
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
    wx_fav = fav;
    wx_arrow_deg = deg;
    if (flip) radar_draw_background();
    wx_arrow_dim = dim;
    strlcpy(wx_arrow_text, txt, sizeof(wx_arrow_text));
    if (rwy_obj) lv_obj_invalidate(rwy_obj);
}

void weather_timer_cb(lv_timer_t *t)
{
    static uint32_t seen;
    static int ticks;
    if (wx == NULL) return;
    if (weather_version() != seen) {
        seen = weather_version();
        weather_get(wx);
        wx_radar_update();
    }
    if (++ticks >= 60) { ticks = 0; wx_radar_update(); }    /* once a minute: an old report goes faint */
}

/* --- Live traffic (1.0, ticket 12) ----------------------------------------------------
 * adsb.c posts finished batches to adsb_queue; each replaces the table.    */
void adsb_timer_cb(lv_timer_t *t)
{
    static int ticks;
    adsb_batch_t *b;
    if (xQueueReceive(adsb_queue, &b, 0) != pdTRUE) {
        unsigned age = last_data_us ? (unsigned)((esp_timer_get_time() - last_data_us) / 1000000) : 0;
        if (age > DROP_S && traffic_n > 0) {               /* too old to trust: clear */
            traffic_n = 0;
            blips_place();
        }
        if (++ticks >= 5) { ticks = 0; side_show(); }      /* once a second */
        return;
    }
    last_data_us = esp_timer_get_time();
    batches++;
    memcpy(traffic, b->ac, b->n * sizeof(aircraft_t));
    traffic_n = b->n;
    if (use && b->use_ready) { *use = b->use; use_radar_update(); }   /* ticket 24 */
    free(b);
    traffic_compute_geometry(traffic, traffic_n, centre->lat, centre->lon);
    traffic_sort(traffic, traffic_n);
    fix_us = last_data_us;
    blips_assign();
    trails_update(last_data_us);
    side_show();
}

/* --- The feeds, for the board's vitals (/health) ----------------------------------- */
void status_vitals(vitals_t *v)
{
    int64_t now = esp_timer_get_time();
    v->n_feeds = 0;
    vitals_feed_t *f = &v->feeds[v->n_feeds++];
    unsigned age = last_data_us ? (unsigned)((now - last_data_us) / 1000000) : 0;
    *f = (vitals_feed_t){ .name = "Planes (adsb.fi)", .ok = batches, .age_s = last_data_us ? (int32_t)age : -1,
                          .state = last_data_us == 0 ? "waiting" : age > STALE_S ? "stale" : "live" };

    static forecast_t fc;                                    /* static: 300 bytes off the stack */
    forecast_get(&fc);
    forecast_stats_t fs;
    forecast_stats(&fs);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Forecast (Open-Meteo)", .ok = fs.asked - fs.failed, .failed = fs.failed,
                          .age_s = fc.have ? (int32_t)((now - fc.fetched_us) / 1000000) : -1,
                          .state = fc.have ? "ok" : "waiting" };

    weather_stats_t ws;
    weather_stats(&ws);
    f = &v->feeds[v->n_feeds++];
    bool have = wx && wx->have && wx->fetched_us;
    *f = (vitals_feed_t){ .name = "METAR (wind arrow)", .ok = ws.asked - ws.failed, .failed = ws.failed,
                          .age_s = have ? (int32_t)((now - wx->fetched_us) / 1000000) : -1,
                          .state = have ? "ok" : "waiting" };

    gary_stats_t gs;
    gary_stats(&gs);
    static char ogn_state[48];                     /* read by /health later: kept */
    if (gs.ddb_ok < 0 && gs.ddb_listed == 0) snprintf(ogn_state, sizeof(ogn_state), "DDB not asked yet");
    else if (gs.ddb_tracked == 0) snprintf(ogn_state, sizeof(ogn_state), "DDB: %u trackers, none may be shown", gs.ddb_listed);
    else snprintf(ogn_state, sizeof(ogn_state), "%s, %u of %u trackers",
                  gs.ogn_connected ? "connected" : "not connected", gs.ddb_tracked, gs.ddb_listed);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Gary: OGN (N177RF)", .ok = gs.ogn_fixes, .age_s = -1, .state = ogn_state };
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Gary: adsb.fi (both)", .ok = gs.adsb_fixes, .age_s = -1,
                          .state = gs.adsb_asked ? "asked every 30 s" : "not asked yet" };
    (void)TAG;
}
