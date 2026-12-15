/*
 * Gift Radar · wx.h: the airport's wind, from its METAR, and the runways.
 * From Plane Radar 1.0 (ticket 23), cut down to what the Planes window
 * uses: the wind arrow and the runway in use. Pure C plus cJSON.
 *
 * The METAR comes from aviationweather.gov (NOAA's Aviation Weather
 * Center), already decoded into JSON. This file reads that JSON, picks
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
#define WX_RAW_MAX    192           /* longest METAR seen: 166 characters       */

typedef struct {
    char     station[5];            /* "EGBB": where the report is from         */
    float    lat, lon;
    time_t   obs;                   /* when observed, UTC; 0 = not known        */
    int16_t  wdir;                  /* degrees TRUE the wind blows FROM, or     */
                                    /* WX_WDIR_VRB / WX_WDIR_NONE               */
    int16_t  wspd;                  /* knots; -1 = not reported                 */
    int16_t  wgst;                  /* gusts, knots; 0 = none                   */
    char     raw[WX_RAW_MAX];       /* the METAR itself                          */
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
