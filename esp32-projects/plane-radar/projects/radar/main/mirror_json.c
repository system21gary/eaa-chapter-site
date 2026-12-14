/*
 * ESP32 Plane Radar · mirror_json.c. Ticket 21 (GJA-1028); the weather: ticket 23;
 * the runway in use: ticket 24.
 */
#include "mirror_json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* A writer that never runs past the end: once it's full, it stops and
 * remembers, and mirror_json() reports 0 instead of broken JSON.       */
typedef struct { char *p; size_t len, max; bool full; } out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->full) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->p + o->len, o->max - o->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->max - o->len) { o->full = true; return; }
    o->len += (size_t)n;
}

/* A JSON string: quotes and backslashes escaped, control characters as
 * \u00XX. Callsigns are plain, but names from the internet may not be. */
static void str(out_t *o, const char *s)
{
    put(o, "\"");
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c && !o->full; c++) {
        if (*c == '"' || *c == '\\') put(o, "\\%c", *c);
        else if (*c < 0x20)          put(o, "\\u%04x", *c);
        else                         put(o, "%c", *c);
    }
    put(o, "\"");
}

static void key_str(out_t *o, const char *key, const char *val) { put(o, "\"%s\":", key); str(o, val); }

/* Ticket 23: the weather, with the words and each runway's wind worked out
 * here, by the board's own code (wx.c), so the page can't disagree.     */
static void put_weather(out_t *o, const mirror_state_t *s)
{
    const wx_report_t *w = s->wx;
    if (w == NULL) { put(o, s->wx_none_near ? "{\"none\":true}" : "null"); return; }
    char t[160];
    put(o, "{");
    key_str(o, "st", w->station);
    put(o, ",\"d\":%.2f,\"obs\":%lld,", s->wx_dist_nm, (long long)w->obs);
    key_str(o, "cat", wx_cat_name(w->cat));
    put(o, ",\"wdir\":%d,\"wspd\":%d,\"wgst\":%d,", w->wdir, w->wspd, w->wgst);
    wx_wind_text(w, t, sizeof(t));  key_str(o, "wind", t);   put(o, ",");
    wx_vis_text(w, t, sizeof(t));   key_str(o, "vis", t);    put(o, ",");
    wx_cloud_text(w, t, sizeof(t)); key_str(o, "cloud", t);  put(o, ",");
    wx_temp_text(w, t, sizeof(t));  key_str(o, "temp", t);   put(o, ",");
    wx_qnh_text(w, t, sizeof(t));   key_str(o, "qnh", t);    put(o, ",");
    key_str(o, "wxs", w->weather);  put(o, ",");
    key_str(o, "raw", w->raw);      put(o, ",");
    key_str(o, "taf", w->taf);
    if (s->wx_awos) {                                       /* ticket 25: "aw": the AWOS; "tf", "tn": whose TAF */
        put(o, ",\"aw\":true,");
        key_str(o, "tf", s->wx_taf_from ? s->wx_taf_from : "");
        put(o, ",\"tn\":%.1f", s->wx_taf_nm);
    }
    wx_rwy_t rw[12];
    int best;
    size_t n = wx_runways(w, s->centre, rw, 12, &best);
    put(o, ",\"best\":%d,\"rw\":[", best);
    for (size_t i = 0; i < n; i++) {
        put(o, "%s{", i ? "," : "");
        key_str(o, "n", rw[i].name);
        put(o, ",\"i\":%u,\"hd\":%.1f,\"x\":%.1f,\"g\":%.1f,\"ap\":%s}", rw[i].idx, rw[i].head_kt, rw[i].cross_kt,
            rw[i].gust_cross_kt, rw[i].approx ? "true" : "false");
    }
    put(o, "]}");
}

/* Ticket 24: the runway in use. The wind along it is worked out here too
 * (+ head, - tail, whole knots: the board's sum), so the page agrees.   */
static void put_use(out_t *o, const mirror_state_t *s)
{
    const ru_result_t *u = s->use;
    if (u == NULL || s->centre == NULL || strcmp(u->code, s->centre->code) != 0) { put(o, "null"); return; }
    put(o, "{\"r\":%d,\"e\":%u,\"h\":%u,\"v\":%u,\"of\":%u,\"t\":%lld,", u->rwy, u->end, u->hdg,
        u->votes, u->of, (long long)u->newest);
    key_str(o, "n", u->names);
    const wx_report_t *w = s->wx;
    if (u->rwy >= 0 && w && w->wspd > 0 && w->wdir >= 0)
        put(o, ",\"hd\":%ld", lroundf(w->wspd * cosf((w->wdir - u->hdg) * (float)M_PI / 180.0f)));
    put(o, ",\"s\":[");
    for (size_t i = 0; i < u->n_seen; i++) {
        const ru_seen_t *e = &u->seen[i];
        put(o, "%s{", i ? "," : "");
        key_str(o, "c", e->callsign);
        put(o, ",");
        key_str(o, "n", e->name);
        put(o, ",\"a\":%s,\"t\":%lld}", e->arrival ? "true" : "false", (long long)e->when);
    }
    put(o, "]}");
}

size_t mirror_json(char *out, size_t max, const mirror_state_t *s)
{
    out_t o = { out, 0, max, false };
    if (max == 0) return 0;
    put(&o, "{\"v\":1,");
    key_str(&o, "version", s->version);
    put(&o, ",\"now\":%lld,\"utc_off\":%d,", (long long)s->now, s->utc_offset_min);
    key_str(&o, "zone", s->zone_abbr);
    put(&o, ",\"h12\":%s,\"range\":%u,\"source\":%u,\"sweep\":%s,\"fix_age\":%lld,",
        s->h12 ? "true" : "false", s->range_nm, s->source, s->sweep ? "true" : "false", (long long)s->fix_age_ms);
    key_str(&o, "banner", s->banner);
    put(&o, ",\"banner_warn\":%s,", s->banner_warning ? "true" : "false");
    key_str(&o, "sel", s->selected);

    /* The centre and its runway diagram (in the board's units, x east, y south). */
    const airport_t *c = s->centre;
    put(&o, ",\"centre\":{");
    key_str(&o, "code", c ? c->code : "");
    put(&o, ",");
    key_str(&o, "name", c ? c->name : "");
    put(&o, ",\"lat\":%.6f,\"lon\":%.6f,\"rwy\":[", c ? c->lat : 0.0, c ? c->lon : 0.0);
    for (int i = 0; c && s->runways && i < c->rwy_count; i++) {
        const runway_t *r = &s->runways[c->rwy_first + i];
        put(&o, "%s[%d,%d,%d,%d]", i ? "," : "", r->x1, r->y1, r->x2, r->y2);
    }
    put(&o, "]},\"wx\":");
    put_weather(&o, s);
    put(&o, ",\"use\":");
    put_use(&o, s);
    put(&o, ",\"watched\":");
    str(&o, s->watched ? s->watched->code : "");
    put(&o, ",\"linked\":%s,", s->linked ? "true" : "false");

    /* The aircraft: what the radar knows, and where it was when last heard. */
    put(&o, "\"ac\":[");
    for (size_t i = 0; i < s->n; i++) {
        const aircraft_t *a = &s->ac[i];
        put(&o, "%s{", i ? "," : "");
        key_str(&o, "hex", a->hex);             put(&o, ",");
        key_str(&o, "cs", a->callsign);         put(&o, ",");
        key_str(&o, "reg", a->blocked ? "" : a->reg);   put(&o, ",");   /* privacy, as on the board */
        key_str(&o, "type", a->type);           put(&o, ",");
        key_str(&o, "desc", a->desc);           put(&o, ",");
        key_str(&o, "sq", a->squawk);
        put(&o, ",\"lat\":%.6f,\"lon\":%.6f,\"alt\":%ld,\"gnd\":%s,\"gs\":%u,\"trk\":%u,\"vs\":%d,\"age\":%.1f,"
                "\"src\":%u,\"cat\":%u,\"blk\":%s",
            a->lat, a->lon, (long)a->alt_ft, a->on_ground ? "true" : "false", a->gs_kt, a->track_deg,
            a->vrate_fpm, a->pos_age_s, a->source, a->category, a->blocked ? "true" : "false");
        route_t r;
        if (s->route && a->callsign[0] && !a->blocked && s->route(a->callsign, &r) && r.found) {
            put(&o, ",");  key_str(&o, "from", r.from.icao);
            put(&o, ",");  key_str(&o, "to", r.to.icao);
            put(&o, ",");  key_str(&o, "from_iata", r.from.iata);   /* stage 3: names, and the board's */
            put(&o, ",");  key_str(&o, "to_iata", r.to.iata);       /* honesty check: does it fit?   */
            put(&o, ",");  key_str(&o, "from_name", r.from.name);
            put(&o, ",");  key_str(&o, "to_name", r.to.name);
            put(&o, ",\"rfit\":%s", route_fits(&r, a->lat, a->lon) ? "true" : "false");
        }
        airline_t al;
        if (s->airline && a->callsign[0] && !a->blocked && s->airline(a->callsign, &al)) {
            put(&o, ",");  key_str(&o, "airline", al.name);
            put(&o, ",");  key_str(&o, "radio", al.radio);
        }
        put(&o, "}");
    }

    /* The Movements board. */
    put(&o, "],\"mv_ready\":%s,\"arr\":[", s->movements_ready ? "true" : "false");
    for (size_t i = 0; i < s->n_arr; i++) {
        const mv_arriving_t *a = &s->arr[i];
        put(&o, "%s{", i ? "," : "");
        key_str(&o, "hex", a->hex);  put(&o, ",");
        key_str(&o, "cs", a->callsign);  put(&o, ",");
        key_str(&o, "from", a->from);
        put(&o, ",\"likely\":%s,\"dist\":%.1f,\"eta\":%d}", a->likely ? "true" : "false", a->dist_nm, a->eta_min);
    }
    put(&o, "],\"dep\":[");
    for (size_t i = 0; i < s->n_dep; i++) {
        const mv_departing_t *d = &s->dep[i];
        put(&o, "%s{", i ? "," : "");
        key_str(&o, "hex", d->hex);  put(&o, ",");
        key_str(&o, "cs", d->callsign);  put(&o, ",");
        key_str(&o, "to", d->to);
        put(&o, ",\"dist\":%.1f,\"alt\":%ld}", d->dist_nm, (long)d->alt_ft);
    }
    put(&o, "],\"log\":[");
    for (size_t i = 0; i < s->n_ev; i++) {
        const mv_event_t *e = &s->ev[i];
        put(&o, "%s{\"t\":%lld,\"arr\":%s,\"inf\":%s,", i ? "," : "", (long long)e->when,
            e->arrival ? "true" : "false", e->inferred ? "true" : "false");
        key_str(&o, "cs", e->callsign);  put(&o, ",");
        key_str(&o, "tail", e->tail);    put(&o, ",");
        key_str(&o, "type", e->type);    put(&o, ",");
        key_str(&o, "other", e->other_end);  put(&o, ",");
        key_str(&o, "field", e->field);
        put(&o, "}");
    }
    put(&o, "]}");
    if (o.full) {
        if (max >= 3) memcpy(out, "{}", 3);
        else out[0] = '\0';
        return 0;
    }
    return o.len;
}
