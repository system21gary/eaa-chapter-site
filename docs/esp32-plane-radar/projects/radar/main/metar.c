/*
 * ESP32 Plane Radar · metar.c. Ticket 25 (the airport's own weather station).
 *
 * One group at a time, left to right, the way a pilot reads it. Each
 * reader below looks at one word ("token") and says whether it was its
 * kind; the first that says yes takes it.
 */
#include "metar.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOK_MAX 40                              /* no METAR has more words before RMK */

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

static bool digits(const char *s, int n)         /* exactly n digits at s (and maybe more after) */
{
    for (int i = 0; i < n; i++) if (!is_digit(s[i])) return false;
    return true;
}

static int num(const char *s, int n)             /* the n digits at s as a number */
{
    int v = 0;
    for (int i = 0; i < n; i++) v = v * 10 + (s[i] - '0');
    return v;
}

/* --- The day and time: "142229Z" is day 14, 22:29 UTC, of this month ... or last month's. */
static long days_from_civil(int y, int m, int d)   /* days since 1970-01-01 (H. Hinnant's sum) */
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int days_in_month(int y, int m)
{
    static const int D[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m == 2 && leap ? 29 : D[m - 1];
}

static time_t obs_time(int day, int hh, int mm, time_t now)
{
    if (now < 1600000000) return 0;              /* the clock isn't set: not known */
    struct tm t;
    gmtime_r(&now, &t);
    int y = t.tm_year + 1900, m = t.tm_mon + 1;
    for (int back = 0; back < 3; back++) {       /* this month, else the one before (a report from the 31st, read on the 1st) */
        if (day <= days_in_month(y, m)) {
            time_t x = (time_t)days_from_civil(y, m, day) * 86400 + hh * 3600 + mm * 60;
            if (x <= now + 3600) return x;       /* up to an hour ahead: clocks differ a little */
        }
        if (--m == 0) { m = 12; y--; }
    }
    return 0;
}

/* --- Wind: 22005KT, 22005G15KT, VRB03KT, 00000KT, 220105KT, 05003MPS ... */
static bool read_wind(const char *s, wx_report_t *w)
{
    size_t n = strlen(s);
    double k = 1;                                /* to knots */
    if (n > 2 && strcmp(s + n - 2, "KT") == 0) n -= 2;
    else if (n > 3 && strcmp(s + n - 3, "MPS") == 0) { n -= 3; k = 1.943844; }
    else if (n > 3 && strcmp(s + n - 3, "KMH") == 0) { n -= 3; k = 0.539957; }
    else return false;
    if (n == 5 && strncmp(s, "/////", 5) == 0) return true;        /* there, but not measured */
    int dir;
    if (strncmp(s, "VRB", 3) == 0) dir = WX_WDIR_VRB;
    else if (digits(s, 3) && num(s, 3) <= 360) dir = num(s, 3) % 360;   /* 360 means north */
    else return false;
    const char *p = s + 3, *end = s + n;
    int sl = 0;
    while (p + sl < end && is_digit(p[sl])) sl++;
    if (sl < 2 || sl > 3) return false;
    int spd = num(p, sl), gst = 0;
    p += sl;
    if (p < end && *p == 'G') {
        int gl = 0;
        p++;
        while (p + gl < end && is_digit(p[gl])) gl++;
        if (gl < 2 || gl > 3) return false;
        gst = num(p, gl);
        p += gl;
    }
    if (p != end) return false;
    w->wdir = (int16_t)dir;
    w->wspd = (int16_t)lround(spd * k);
    w->wgst = gst > 0 ? (int16_t)lround(gst * k) : 0;
    if (w->wdir == 0 && dir != WX_WDIR_VRB && num(s, 3) == 0)        /* 000: no direction (north is 360) */
        w->wdir = w->wspd == 0 ? WX_WDIR_NONE : WX_WDIR_VRB;      /* 00000KT calm; 00023KT: variable */
    return true;
}

static bool is_wind_range(const char *s)         /* "180V240": the wind swings between: skipped */
{
    return strlen(s) == 7 && digits(s, 3) && s[3] == 'V' && digits(s + 4, 3);
}

/* --- Visibility: 9999, 4000, 0800NDV, CAVOK; 10SM, P6SM, 1/2SM, M1/4SM, "1 1/2SM" */
static bool read_fraction(const char *s, size_t n, double *out)   /* "1/2" */
{
    const char *sl = memchr(s, '/', n);
    if (sl == NULL || sl == s || sl == s + n - 1) return false;
    for (const char *p = s; p < s + n; p++) if (p != sl && !is_digit(*p)) return false;
    int a = atoi(s), b = atoi(sl + 1);
    if (b <= 0) return false;
    *out = (double)a / b;
    return true;
}

static bool read_vis_miles(const char *s, const char *before, wx_report_t *w)
{
    size_t n = strlen(s);
    if (n < 3 || strcmp(s + n - 2, "SM") != 0) return false;
    n -= 2;
    bool plus = false;
    if (*s == 'P' || *s == 'M') { plus = *s == 'P'; s++; n--; }   /* P6SM: more than 6; M1/4SM: less than 1/4 */
    double v;
    if (n > 0 && memchr(s, '/', n)) {
        if (!read_fraction(s, n, &v)) return false;
        if (before && *before && strlen(before) <= 2 && digits(before, (int)strlen(before)))
            v += atoi(before);                                     /* "1 1/2SM": the whole miles came first */
    } else {
        if (n == 0 || n > 3 || !digits(s, (int)n)) return false;
        v = atoi(s);
    }
    w->visib_sm = (float)v;
    w->visib_plus = plus || (n == 2 && v == 10);                   /* 10SM is the most most stations report: "10+" */
    return true;
}

static bool is_direction(const char *s)          /* "4000NE": the visibility that way */
{
    static const char *D[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW", "NDV" };
    for (size_t i = 0; i < sizeof(D) / sizeof(D[0]); i++) if (strcmp(s, D[i]) == 0) return true;
    return false;
}

static bool read_vis_metres(const char *s, wx_report_t *w)
{
    size_t n = strlen(s);
    int m;
    if ((n == 3 || n == 4) && digits(s, (int)n - 2) && strcmp(s + n - 2, "KM") == 0) m = num(s, (int)n - 2) * 1000;   /* "12KM" */
    else if (digits(s, 4) && (s[4] == '\0' || is_direction(s + 4))) m = num(s, 4);
    else return false;
    if (m == 9999) {                                               /* "10 km or more" */
        w->visib_sm = 6;
        w->visib_plus = true;
    } else {
        w->visib_sm = (float)(round(m / 1609.34 * 100) / 100);     /* miles, as aviationweather.gov gives them */
        w->visib_plus = false;
    }
    return true;
}

/* --- Weather: -RA, +TSRA, VCSH, BR, FZFG ... (intensity, then two-letter codes) */
static bool is_weather(const char *s)
{
    static const char *CODES = "MIPRBCDRBLSHTSFZDZRASNSGICPLGRGSUPBRFGFUVADUSAHZPYPOSQFCSSDS";
    if (*s == '-' || *s == '+') s++;
    if (strncmp(s, "VC", 2) == 0) s += 2;                          /* in the vicinity (and "-VCTSRA") */
    size_t n = strlen(s);
    if (n == 0 || n % 2 || n > 8) return false;
    for (size_t i = 0; i < n; i += 2) {
        bool known = false;
        for (const char *c = CODES; *c && !known; c += 2) known = s[i] == c[0] && s[i + 1] == c[1];
        if (!known) return false;
    }
    return true;
}

/* --- Cloud: FEW030, SCT045CB, BKN012TCU, OVC///, VV002 (sky hidden), CLR, SKC, NSC, NCD */
static int cover_rank(const char *c)
{
    static const char *R[] = { "FEW", "SCT", "BKN", "OVC", "OVX" };
    for (int i = 0; i < 5; i++) if (strcmp(c, R[i]) == 0) return i + 1;
    return 0;
}

static void add_cloud(wx_report_t *w, const char *cover, int32_t base)
{
    if (w->n_clouds >= WX_CLOUDS_MAX) return;
    strlcpy(w->clouds[w->n_clouds].cover, cover, sizeof(w->clouds[0].cover));
    w->clouds[w->n_clouds++].base_ft = base;
    if (cover_rank(cover) > cover_rank(w->cover)) strlcpy(w->cover, cover, sizeof(w->cover));   /* the summary: the most cloud */
}

static bool read_cloud(const char *s, wx_report_t *w)
{
    if (strcmp(s, "CLR") == 0 || strcmp(s, "NSC") == 0 || strcmp(s, "NCD") == 0) {
        if (!w->cover[0]) strlcpy(w->cover, "CLR", sizeof(w->cover));   /* aviationweather.gov says CLR for all three */
        return true;
    }
    if (strcmp(s, "SKC") == 0) {
        if (!w->cover[0]) strlcpy(w->cover, "SKC", sizeof(w->cover));
        return true;
    }
    if (strncmp(s, "VV", 2) == 0 && (digits(s + 2, 3) || strncmp(s + 2, "///", 3) == 0) && s[5] == '\0') {
        if (digits(s + 2, 3)) {                                    /* VV///: hidden, how far unknown: left out */
            w->vert_vis_ft = num(s + 2, 3) * 100;                  /* the sky is hidden: as good as overcast */
            add_cloud(w, "OVX", w->vert_vis_ft);
        }
        return true;
    }
    char c[4];
    strlcpy(c, s, sizeof(c));
    if (strlen(s) < 6 || !cover_rank(c) || strcmp(c, "OVX") == 0) return false;
    const char *h = s + 3, *rest = s + 6;
    bool known = digits(h, 3);
    if (!known && strncmp(h, "///", 3) != 0) return false;
    if (*rest && strcmp(rest, "CB") != 0 && strcmp(rest, "TCU") != 0 && strcmp(rest, "///") != 0) return false;
    if (known) add_cloud(w, c, num(h, 3) * 100);                   /* "BKN///": no height, left out */
    return true;
}

/* --- Temperature and dew point: 09/M02, M01/M03, 25/ (no dew point), //// */
static bool read_temp_part(const char *s, size_t n, float *out)
{
    bool minus = n == 3 && s[0] == 'M';
    if (minus) { s++; n--; }
    if (n != 2 || !digits(s, 2)) return false;
    *out = minus ? -(float)num(s, 2) : (float)num(s, 2);
    return true;
}

static bool read_temps(const char *s, wx_report_t *w)
{
    const char *sl = strchr(s, '/');
    if (sl == NULL) return false;
    size_t a = (size_t)(sl - s), b = strlen(sl + 1);
    if (a < 2 || a > 3 || b > 3) return false;
    if (strchr(sl + 1, '/') && strspn(sl + 1, "/") != b) return false;   /* "11///": no dew point */
    float t, d;
    if (!read_temp_part(s, a, &t)) return false;
    w->has_temp = true;
    w->temp_c = t;
    if (b && read_temp_part(sl + 1, b, &d)) {
        w->has_dewp = true;
        w->dewp_c = d;
    }
    return true;
}

/* --- In the remarks (USA, Canada): T02680247 is 26.8 and 24.7 degrees, to a tenth.
 * aviationweather.gov uses it when it's there, and so do we.                  */
static bool read_tenths(const char *s, float *out)
{
    if ((s[0] != '0' && s[0] != '1') || !digits(s + 1, 3)) return false;
    *out = (s[0] == '1' ? -1 : 1) * num(s + 1, 3) / 10.0f;
    return true;
}

static void read_remark_temps(const char *s, wx_report_t *w)
{
    size_t n = strlen(s);
    float t, d;
    if (s[0] != 'T' || (n != 5 && n != 9) || !read_tenths(s + 1, &t)) return;
    w->has_temp = true;
    w->temp_c = t;
    if (n == 9 && read_tenths(s + 5, &d)) {
        w->has_dewp = true;
        w->dewp_c = d;
    }
}

/* --- Pressure: A2988 (inches of mercury x 100), Q1019 (hPa) */
static bool read_pressure(const char *s, wx_report_t *w)
{
    if ((s[0] != 'A' && s[0] != 'Q') || !digits(s + 1, 4) || s[5] != '\0') return false;
    /* A2984: 29.84 to 29.85 inches (the station drops the rest). aviationweather.gov
     * takes the middle, 29.845, in hPa to a tenth: 1010.6. So do we, to agree.  */
    float hpa = s[0] == 'Q' ? (float)num(s + 1, 4)
                           : (float)(round((num(s + 1, 4) + 0.25) / 100.0 * 33.8639 * 10) / 10);
    if (hpa > 850 && hpa < 1100) w->qnh_hpa = hpa;
    return true;
}

/* Does the METAR use statute miles (USA, Canada)? Then miles and inches (as wx.c). */
static bool says_miles(const char *raw)
{
    for (const char *p = raw; (p = strstr(p, "SM")) != NULL; p += 2) {
        bool word_end = p[2] == ' ' || p[2] == '\0';
        bool after_digit = p > raw && ((p[-1] >= '0' && p[-1] <= '9') || p[-1] == '/');
        if (word_end && after_digit) return true;
    }
    return false;
}

bool metar_parse(const char *raw, time_t now, wx_report_t *w)
{
    memset(w, 0, sizeof(*w));
    w->wdir = WX_WDIR_NONE;
    w->wspd = -1;
    w->visib_sm = -1;
    w->vert_vis_ft = -1;
    if (raw == NULL) return false;

    /* The text, tidied: printable ASCII, one space between words, no "=" at the end. */
    size_t n = 0;
    for (const char *p = raw; *p && n + 1 < sizeof(w->raw); p++) {
        char c = (*p >= 32 && *p < 127) ? *p : ' ';
        if (c == ' ' && (n == 0 || w->raw[n - 1] == ' ')) continue;
        w->raw[n++] = c;
    }
    while (n && (w->raw[n - 1] == ' ' || w->raw[n - 1] == '=')) n--;
    w->raw[n] = '\0';
    w->us_units = says_miles(w->raw);

    char buf[WX_RAW_MAX];                        /* split into words */
    strlcpy(buf, w->raw, sizeof(buf));
    char *tok[TOK_MAX];
    int nt = 0;
    for (char *save = NULL, *t = strtok_r(buf, " ", &save); t && nt < TOK_MAX; t = strtok_r(NULL, " ", &save))
        tok[nt++] = t;

    int i = 0;
    if (i < nt && (strcmp(tok[i], "METAR") == 0 || strcmp(tok[i], "SPECI") == 0)) i++;
    /* The station: four letters or digits, at least one a letter ("K5B2"). */
    if (i >= nt || strlen(tok[i]) != 4) return false;
    bool letter = false;
    for (int k = 0; k < 4; k++) {
        char c = tok[i][k];
        if (!is_upper(c) && !is_digit(c)) return false;
        letter |= is_upper(c);
    }
    if (!letter) return false;
    strlcpy(w->station, tok[i++], sizeof(w->station));
    /* The day and time: "142229Z". */
    if (i >= nt || strlen(tok[i]) != 7 || !digits(tok[i], 6) || tok[i][6] != 'Z') return false;
    int day = num(tok[i], 2), hh = num(tok[i] + 2, 2), mm = num(tok[i] + 4, 2);
    if (day < 1 || day > 31 || hh > 23 || mm > 59) return false;
    w->obs = obs_time(day, hh, mm, now);
    i++;

    bool wind = false, vis = false, temps = false, pressure = false, sky = false;
    size_t wl = 0;
    for (; i < nt; i++) {
        const char *s = tok[i];
        if (strcmp(s, "RMK") == 0) {                               /* remarks: only the exact temperatures */
            while (++i < nt) read_remark_temps(tok[i], w);
            break;
        }
        if (strcmp(s, "NOSIG") == 0 || strcmp(s, "BECMG") == 0 || strcmp(s, "TEMPO") == 0) break;
        if (strcmp(s, "NIL") == 0) return false;                   /* "no report" */
        if (strcmp(s, "AUTO") == 0 || strcmp(s, "COR") == 0) continue;
        if (!wind && read_wind(s, w)) { wind = true; continue; }
        if (is_wind_range(s)) continue;
        if (strcmp(s, "CAVOK") == 0) {                             /* 10 km+, no cloud below 5000 ft, no weather */
            w->visib_sm = 6;
            w->visib_plus = true;
            strlcpy(w->cover, "CAVOK", sizeof(w->cover));
            vis = sky = true;
            continue;
        }
        if (!vis && !temps && (read_vis_miles(s, i > 0 ? tok[i - 1] : NULL, w) || read_vis_metres(s, w))) { vis = true; continue; }
        if (!vis && !temps && i + 1 < nt && strlen(s) <= 2 && digits(s, (int)strlen(s))) continue;   /* "1" of "1 1/2SM" */
        if (s[0] == 'R' && is_digit(s[1]) && strchr(s, '/')) continue;   /* runway visual range: skipped */
        if (!temps && is_weather(s)) {
            size_t k = strlen(s);
            if (wl + (wl ? 1 : 0) + k < sizeof(w->weather)) {
                if (wl) w->weather[wl++] = ' ';
                memcpy(w->weather + wl, s, k + 1);
                wl += k;
            }
            continue;
        }
        if (!temps && read_cloud(s, w)) { sky = true; continue; }
        if (!temps && read_temps(s, w)) { temps = true; continue; }
        if (!pressure && read_pressure(s, w)) { pressure = true; continue; }
        /* anything else ("//", "////", "WS", "A02" ...): not ours, skipped */
    }
    w->cat = sky ? metar_category(w) : WX_CAT_UNKNOWN;          /* like aviationweather.gov: none without a sky report */
    return true;
}

wx_cat_t metar_category(const wx_report_t *w)
{
    if (w->visib_sm < 0) return WX_CAT_UNKNOWN;
    int32_t ceiling = -1;                        /* the lowest broken, overcast or hidden layer */
    for (int i = 0; i < w->n_clouds; i++) {
        const wx_cloud_t *c = &w->clouds[i];
        if (cover_rank(c->cover) >= 3 && c->base_ft >= 0 && (ceiling < 0 || c->base_ft < ceiling)) ceiling = c->base_ft;
    }
    float v = w->visib_sm;
    if ((ceiling >= 0 && ceiling < 500) || v < 1)    return WX_CAT_LIFR;
    if ((ceiling >= 0 && ceiling < 1000) || v < 3)   return WX_CAT_IFR;
    if ((ceiling >= 0 && ceiling <= 3000) || v <= 5) return WX_CAT_MVFR;
    return WX_CAT_VFR;
}
