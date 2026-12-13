/*
 * ESP32 Plane Radar · wx.c. Ticket 23 (weather).
 */
#include "wx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

/* Visibility: a number of statute miles (4.97), or text: "10+", "6+"
 * (at least that), and just in case "1/2" or "1 1/2".                 */
static void read_visibility(const cJSON *obj, wx_report_t *w)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, "visib");
    w->visib_sm = -1;
    w->visib_plus = false;
    if (cJSON_IsNumber(v) && isfinite(v->valuedouble) && v->valuedouble >= 0) {
        w->visib_sm = (float)v->valuedouble;
    } else if (cJSON_IsString(v) && v->valuestring) {
        const char *s = v->valuestring;
        char *end;
        double whole = strtod(s, &end);
        if (end == s || !isfinite(whole) || whole < 0) return;
        if (*end == '/') {                                  /* "1/2" */
            double d = strtod(end + 1, NULL);
            if (d > 0 && isfinite(d)) w->visib_sm = (float)(whole / d);
            return;
        }
        if (*end == ' ' && strchr(end, '/')) {              /* "1 1/2" */
            char *e2;
            double n = strtod(end + 1, &e2);
            double d = (*e2 == '/') ? strtod(e2 + 1, NULL) : 0;
            if (d > 0 && isfinite(n) && isfinite(d)) whole += n / d;
        }
        w->visib_sm = (float)whole;
        w->visib_plus = strchr(s, '+') != NULL;
    }
}

/* Does the METAR use statute miles (USA, Canada)? Then miles and inches. */
static bool says_miles(const char *raw)
{
    for (const char *p = raw; (p = strstr(p, "SM")) != NULL; p += 2) {
        bool word_end = p[2] == ' ' || p[2] == '\0';
        bool after_digit = p > raw && ((p[-1] >= '0' && p[-1] <= '9') || p[-1] == '/');
        if (word_end && after_digit) return true;        /* "10SM", "1/2SM" */
    }
    return false;
}

static wx_cat_t read_cat(const cJSON *obj)
{
    char c[6];
    copy_str(c, sizeof(c), obj, "fltCat");
    if (strcmp(c, "VFR") == 0)  return WX_CAT_VFR;
    if (strcmp(c, "MVFR") == 0) return WX_CAT_MVFR;
    if (strcmp(c, "IFR") == 0)  return WX_CAT_IFR;
    if (strcmp(c, "LIFR") == 0) return WX_CAT_LIFR;
    return WX_CAT_UNKNOWN;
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
    read_visibility(obj, w);
    w->has_temp = get_num(obj, "temp", &x) && fabs(x) < 100;
    if (w->has_temp) w->temp_c = (float)x;
    w->has_dewp = get_num(obj, "dewp", &x) && fabs(x) < 100;
    if (w->has_dewp) w->dewp_c = (float)x;
    w->qnh_hpa = (get_num(obj, "altim", &x) && x > 850 && x < 1100) ? (float)x : 0;
    w->cat = read_cat(obj);
    copy_str(w->weather, sizeof(w->weather), obj, "wxString");
    copy_str(w->cover, sizeof(w->cover), obj, "cover");

    const cJSON *clouds = cJSON_GetObjectItemCaseSensitive(obj, "clouds");
    const cJSON *c;
    cJSON_ArrayForEach(c, clouds) {
        if (w->n_clouds >= WX_CLOUDS_MAX || !cJSON_IsObject(c)) break;
        wx_cloud_t *k = &w->clouds[w->n_clouds];
        copy_str(k->cover, sizeof(k->cover), c, "cover");
        k->base_ft = (get_num(c, "base", &x) && x >= 0 && x < 100000) ? (int32_t)lround(x) : -1;
        if (k->cover[0]) w->n_clouds++;
    }
    w->vert_vis_ft = (get_num(obj, "vertVis", &x) && x >= 0 && x < 100000) ? (int32_t)lround(x) : -1;
    copy_str(w->raw, sizeof(w->raw), obj, "rawOb");
    w->us_units = says_miles(w->raw);
    copy_str(w->taf, sizeof(w->taf), obj, "rawTaf");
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

/* --- Words ------------------------------------------------------------------------ */
void wx_wind_text(const wx_report_t *w, char *out, size_t len)
{
    if (w->wspd < 0)           snprintf(out, len, "Not reported");
    else if (w->wspd == 0)     snprintf(out, len, "Calm");
    else if (w->wdir == WX_WDIR_NONE) snprintf(out, len, "%d kt, direction missing", w->wspd);
    else if (w->wdir == WX_WDIR_VRB) {
        if (w->wgst > w->wspd) snprintf(out, len, "VRB %dG%d kt", w->wspd, w->wgst);
        else                   snprintf(out, len, "VRB %d kt", w->wspd);
    } else {
        int d = w->wdir == 0 ? 360 : w->wdir;               /* METAR says 360, not 000 */
        if (w->wgst > w->wspd) snprintf(out, len, "%03d/%02dG%02d kt", d, w->wspd, w->wgst);
        else                   snprintf(out, len, "%03d/%02d kt", d, w->wspd);
    }
}

void wx_vis_text(const wx_report_t *w, char *out, size_t len)
{
    float sm = w->visib_sm;
    if (sm < 0) { snprintf(out, len, "-"); return; }
    if (w->us_units) {
        if (w->visib_plus)            snprintf(out, len, "%.0f+ SM", sm);
        else if (fabsf(sm - 0.25f) < 0.01f) snprintf(out, len, "1/4 SM");
        else if (fabsf(sm - 0.5f) < 0.01f)  snprintf(out, len, "1/2 SM");
        else if (fabsf(sm - 0.75f) < 0.01f) snprintf(out, len, "3/4 SM");
        else if (sm < 3 && fabsf(sm - roundf(sm)) > 0.05f) snprintf(out, len, "%.1f SM", roundf(sm * 10) / 10);   /* 1.25: 1.3 */
        else                          snprintf(out, len, "%.0f SM", sm);
        return;
    }
    if (w->visib_plus && sm >= 6) { snprintf(out, len, "10 km+"); return; }   /* 9999 */
    long m = lroundf(sm * 1609.34f);                        /* back to metres, as the METAR had */
    if (m >= 5000)     snprintf(out, len, "%ld km", (m + 500) / 1000);
    else if (m >= 800) snprintf(out, len, "%ld m", (m + 50) / 100 * 100);
    else               snprintf(out, len, "%ld m", (m + 25) / 50 * 50);
}

void wx_cloud_text(const wx_report_t *w, char *out, size_t len)
{
    if (len == 0) return;
    out[0] = '\0';
    if (strcmp(w->cover, "CAVOK") == 0) { snprintf(out, len, "CAVOK"); return; }
    if (w->n_clouds == 0) {
        if (w->vert_vis_ft >= 0) snprintf(out, len, "Sky hidden, VV %ld ft", (long)w->vert_vis_ft);
        else if (strcmp(w->cover, "CLR") == 0 || strcmp(w->cover, "SKC") == 0) snprintf(out, len, "Sky clear");
        else if (strcmp(w->cover, "NSC") == 0) snprintf(out, len, "No significant cloud");
        else if (strcmp(w->cover, "NCD") == 0) snprintf(out, len, "No cloud detected");
        else snprintf(out, len, "-");
        return;
    }
    size_t n = 0;
    for (int i = 0; i < w->n_clouds && n + 1 < len; i++) {
        const wx_cloud_t *c = &w->clouds[i];
        int k = c->base_ft >= 0 ? snprintf(out + n, len - n, "%s%s %ld", i ? ", " : "", c->cover, (long)c->base_ft)
                                : snprintf(out + n, len - n, "%s%s", i ? ", " : "", c->cover);
        if (k < 0 || (size_t)k >= len - n) { out[n] = '\0'; return; }   /* no room: stop cleanly */
        n += (size_t)k;
    }
    if (n + 4 < len) strcat(out, " ft");
}

void wx_temp_text(const wx_report_t *w, char *out, size_t len)
{
#define DEG "\xC2\xB0"                                  /* the degree sign, in UTF-8 as LVGL wants */
    if (!w->has_temp)      snprintf(out, len, "-");
    else if (!w->has_dewp) snprintf(out, len, "%ld" DEG "C", lroundf(w->temp_c));
    else                   snprintf(out, len, "%ld" DEG "C, dew %ld" DEG "C", lroundf(w->temp_c), lroundf(w->dewp_c));
}

void wx_qnh_text(const wx_report_t *w, char *out, size_t len)
{
    if (w->qnh_hpa <= 0)  snprintf(out, len, "-");
    else if (w->us_units) snprintf(out, len, "%.2f in (%ld)", w->qnh_hpa / 33.8639f, lroundf(w->qnh_hpa));
    else                  snprintf(out, len, "QNH %ld", (long)floorf(w->qnh_hpa + 0.001f));   /* QNH is rounded down */
}

const char *wx_cat_name(wx_cat_t c)
{
    static const char *N[] = { "", "VFR", "MVFR", "IFR", "LIFR" };
    return (unsigned)c < 5 ? N[c] : "";
}

uint32_t wx_cat_rgb(wx_cat_t c)
{
    static const uint32_t RGB[] = { 0x9e9e9e, 0x4caf50, 0x2196f3, 0xf44336, 0xe040fb };   /* grey, green, blue, red, magenta */
    return (unsigned)c < 5 ? RGB[c] : RGB[0];
}
