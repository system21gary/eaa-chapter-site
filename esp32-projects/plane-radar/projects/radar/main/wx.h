/*
 * ESP32 Plane Radar · wx.h: the airport's weather, read and worked out.
 * Ticket 23 (weather). Pure C plus cJSON: no Wi-Fi, no LVGL, so all of it
 * is tested on a desktop, like the other parsers.
 *
 * The weather comes from aviationweather.gov (NOAA's Aviation Weather
 * Center): METAR (what it is now, every 30 or 60 minutes) and TAF (the
 * forecast), already decoded into JSON. This file reads that JSON, picks
 * the nearest report when the airport has none of its own, and works out
 * the headwind and crosswind on each runway.
 *
 * Directions: METAR wind is in degrees TRUE, and so are the runway
 * directions in airports_data.c (RUNWAY_INFO). Runway numbers, and the wind
 * a tower or ATIS gives you, are MAGNETIC: don't mix the two.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "airports.h"

#define WX_WDIR_VRB   (-1)          /* "VRB": variable, no one direction       */
#define WX_WDIR_NONE  (-2)          /* not reported                             */
#define WX_CLOUDS_MAX 4
#define WX_RAW_MAX    192           /* longest METAR seen: 166 characters       */
#define WX_TAF_MAX    1024          /* a busy airport's TAF: 400-900            */

typedef enum { WX_CAT_UNKNOWN, WX_CAT_VFR, WX_CAT_MVFR, WX_CAT_IFR, WX_CAT_LIFR } wx_cat_t;

typedef struct {
    char    cover[4];               /* "FEW", "SCT", "BKN", "OVC", "OVX"        */
    int32_t base_ft;                /* above the airport; -1 not reported       */
} wx_cloud_t;

typedef struct {
    char     station[5];            /* "EGBB": where the report is from         */
    float    lat, lon;
    time_t   obs;                   /* when observed, UTC; 0 = not known        */
    int16_t  wdir;                  /* degrees TRUE the wind blows FROM, or     */
                                    /* WX_WDIR_VRB / WX_WDIR_NONE               */
    int16_t  wspd;                  /* knots; -1 = not reported                 */
    int16_t  wgst;                  /* gusts, knots; 0 = none                   */
    float    visib_sm;              /* statute miles; -1 = not reported         */
    bool     visib_plus;            /* "6+" or "10+": at least that             */
    bool     has_temp, has_dewp;
    float    temp_c, dewp_c;
    float    qnh_hpa;               /* 0 = not reported                         */
    wx_cat_t cat;                   /* VFR, MVFR, IFR, LIFR (aviationweather.gov) */
    char     weather[24];           /* "-RA BR": rain, mist...; "" = none        */
    char     cover[6];              /* the summary: "CAVOK", "CLR", "BKN"...    */
    wx_cloud_t clouds[WX_CLOUDS_MAX];
    uint8_t  n_clouds;
    int32_t  vert_vis_ft;           /* sky hidden: vertical visibility; -1 none */
    bool     us_units;              /* the METAR says SM: miles and inches      */
    char     raw[WX_RAW_MAX];       /* the METAR itself                          */
    char     taf[WX_TAF_MAX];       /* the TAF itself; "" = none                 */
} wx_report_t;

/* Read an aviationweather.gov /api/data/metar reply (format=json): a list
 * of reports. Picks the one nearest (lat, lon) that has a wind, within
 * 'max_nm', and returns its distance in *dist_nm (0.0 for the airport's
 * own). Returns false if there isn't one, or it isn't the JSON we expect.
 * An empty reply (HTTP 204, "no report") is simply false.               */
bool wx_parse_nearest(const char *json, size_t len, double lat, double lon, float max_nm,
                      wx_report_t *out, float *dist_nm);

/* --- Each runway, against the wind -------------------------------------------- */
typedef struct {
    char    name[4];                /* the end to land on: "33"                 */
    uint8_t idx;                    /* which of the airport's runways (0..)     */
    int16_t hdg;                    /* its direction, degrees true              */
    bool    approx;                 /* direction only from its number (+/- 20)  */
    float   head_kt;                /* + headwind, - tailwind (steady wind),    */
                                    /* in whole knots                           */
    float   cross_kt;               /* + from the right, - from the left        */
    float   gust_cross_kt;          /* the same with the gust: 0 if no gust     */
} wx_rwy_t;

/* For each of the airport's runways, its better end (more headwind), into
 * out[0..max), best first. Returns how many. *best is out[]'s favoured end
 * (0) when there is a wind to favour one, or -1 if the wind is calm,
 * variable or missing (any runway: listed in the table's order).      */
size_t wx_runways(const wx_report_t *w, const airport_t *a, wx_rwy_t *out, size_t max, int *best);

/* The wind split into the runway's direction and across it. Plain maths:
 * angle = wind - runway; head = speed x cos(angle); cross = speed x sin(angle). */
void wx_components(int wind_from_deg, float speed_kt, int runway_deg, float *head_kt, float *cross_kt);

/* --- Words for the screen (ASCII, plus the degree sign: the font has it) ------- */
void wx_wind_text(const wx_report_t *w, char *out, size_t len);    /* "220/05 kt", "VRB 3 kt", "Calm"   */
void wx_vis_text(const wx_report_t *w, char *out, size_t len);     /* "10 km+", "4000 m", "10+ SM"      */
void wx_cloud_text(const wx_report_t *w, char *out, size_t len);   /* "FEW 3500, BKN 900 ft", "CAVOK"   */
void wx_temp_text(const wx_report_t *w, char *out, size_t len);    /* "8\u00b0C, dew 5\u00b0C" (UTF-8 degrees) */
void wx_qnh_text(const wx_report_t *w, char *out, size_t len);     /* "QNH 1019", "30.39 in (1029)"     */
const char *wx_cat_name(wx_cat_t c);                                /* "VFR", ... or ""                  */
uint32_t wx_cat_rgb(wx_cat_t c);                                    /* their usual colours, 0xRRGGBB     */
