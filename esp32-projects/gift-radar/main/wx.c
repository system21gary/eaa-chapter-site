/*
 * Gift Radar · wx.c (from Plane Radar 1.0, ticket 23): the METAR's wind, and the runways.
 */
#include "wx.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "geo.h"

#define DEG2RAD ((float)M_PI / 180.0f)

/* Copy text, keeping plain printable ASCII only (the screen's font). */
static void copy_text(char *dst, size_t size, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < size; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    if (size) dst[i] = '\0';
}

static void copy_str(char *dst, size_t size, const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    copy_text(dst, size, cJSON_IsString(v) ? v->valuestring : "");
}

static bool get_num(const cJSON *obj, const char *key, double *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble)) return false;
    *out = v->valuedouble;
    return true;
}

/* One report (a JSON object) into 'w'. false if it has no position. */
static bool read_report(const cJSON *obj, wx_report_t *w)
{
    double lat, lon, x;
    memset(w, 0, sizeof(*w));
    if (!cJSON_IsObject(obj) || !get_num(obj, "lat", &lat) || !get_num(obj, "lon", &lon)) return false;
    if (fabs(lat) > 90 || fabs(lon) > 180) return false;
    w->lat = (float)lat;
    w->lon = (float)lon;
    copy_str(w->station, sizeof(w->station), obj, "icaoId");
    if (get_num(obj, "obsTime", &x) && x > 0 && x < 4e9) w->obs = (time_t)x;

    const cJSON *wd = cJSON_GetObjectItemCaseSensitive(obj, "wdir");
    w->wdir = WX_WDIR_NONE;
    if (cJSON_IsNumber(wd) && wd->valuedouble >= 0 && wd->valuedouble <= 360) {
        w->wdir = (int16_t)lround(wd->valuedouble) % 360;  /* 360 means north: 0 */
    } else if (cJSON_IsString(wd) && wd->valuestring && strcmp(wd->valuestring, "VRB") == 0) {
        w->wdir = WX_WDIR_VRB;
    }
    w->wspd = (get_num(obj, "wspd", &x) && x >= 0 && x < 300) ? (int16_t)lround(x) : -1;
    w->wgst = (get_num(obj, "wgst", &x) && x > 0 && x < 300) ? (int16_t)lround(x) : 0;
    if (w->wspd == 0 && w->wdir == 0) w->wdir = WX_WDIR_NONE;   /* 00000KT: calm, no direction */
    copy_str(w->raw, sizeof(w->raw), obj, "rawOb");
    return true;
}

bool wx_parse_nearest(const char *json, size_t len, double lat, double lon, float max_nm,
                      wx_report_t *out, float *dist_nm)
{
    if (json == NULL || len == 0) return false;            /* 204: no report */
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON *best = NULL, *item;
    float best_nm = max_nm;
    cJSON_ArrayForEach(item, root) {
        double la, lo, sp;
        if (!cJSON_IsObject(item) || !get_num(item, "lat", &la) || !get_num(item, "lon", &lo)) continue;
        if (!get_num(item, "wspd", &sp)) continue;          /* no wind: no use for runways */
        float d, brg;
        geo_flat(lat, lon, la, lo, &d, &brg);
        if (isfinite(d) && d <= best_nm) {
            best_nm = d;
            best = item;
        }
    }
    bool ok = best != NULL && read_report(best, out);
    if (ok && dist_nm) *dist_nm = best_nm;
    cJSON_Delete(root);                                     /* free the tree at once */
    return ok;
}

/* --- Runways ------------------------------------------------------------------- */
void wx_components(int wind_from_deg, float speed_kt, int runway_deg, float *head_kt, float *cross_kt)
{
    float a = (float)(wind_from_deg - runway_deg) * DEG2RAD;
    *head_kt = speed_kt * cosf(a);                          /* along the runway, towards you */
    *cross_kt = speed_kt * sinf(a);                         /* across it: + from the right   */
}

/* Whole knots, as pilots say them. An exact half (23 kt at 30 degrees: 11.5)
 * goes away from zero, however the sum came out in the last decimal: so the
 * board, its mirror and the desktop prototype always agree.              */
static float whole_kt(float x)
{
    return (float)lroundf(x + (x >= 0 ? 0.001f : -0.001f));
}

size_t wx_runways(const wx_report_t *w, const airport_t *a, wx_rwy_t *out, size_t max, int *best)
{
    size_t n = 0;
    bool wind = w && w->wspd > 0 && w->wdir >= 0;
    *best = -1;
    if (a == NULL) return 0;
    for (int i = 0; i < a->rwy_count && n < max; i++) {
        const runway_info_t *r = &RUNWAY_INFO[a->rwy_first + i];
        wx_rwy_t e[2] = {
            { .idx = (uint8_t)i, .hdg = (int16_t)(r->hdg % 360), .approx = r->approx },
            { .idx = (uint8_t)i, .hdg = (int16_t)((r->hdg + 180) % 360), .approx = r->approx },
        };
        copy_text(e[0].name, sizeof(e[0].name), r->le);
        copy_text(e[1].name, sizeof(e[1].name), r->he);
        for (int k = 0; k < 2 && wind; k++) {
            wx_components(w->wdir, w->wspd, e[k].hdg, &e[k].head_kt, &e[k].cross_kt);
            if (w->wgst > w->wspd) {
                float gh;
                wx_components(w->wdir, w->wgst, e[k].hdg, &gh, &e[k].gust_cross_kt);
            }
        }
        wx_rwy_t *into = (wind && e[1].head_kt > e[0].head_kt + 0.05f) ? &e[1] : &e[0];   /* into the wind (a tie: its first end) */
        into->head_kt = whole_kt(into->head_kt);
        into->cross_kt = whole_kt(into->cross_kt);
        into->gust_cross_kt = whole_kt(into->gust_cross_kt);
        out[n++] = *into;
    }
    if (!wind || n == 0) return n;
    for (size_t i = 1; i < n; i++) {                        /* most headwind first (insertion sort) */
        wx_rwy_t t = out[i];
        size_t j = i;
        for (; j > 0 && out[j - 1].head_kt < t.head_kt; j--) out[j] = out[j - 1];
        out[j] = t;
    }
    *best = 0;
    return n;
}
