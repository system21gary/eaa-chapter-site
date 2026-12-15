/*
 * Mom's Radar · gary_track.h: one aircraft's flights, from the positions we
 * hear (adsb.fi or OGN). Pure C, no ESP-IDF: tested on a PC.
 *
 * A flight starts with the first position that is clearly flying (25 kt or
 * more and not reported on the ground). It goes on while positions keep
 * coming, and is over when the aircraft has been on the ground or slow for
 * 3 minutes, or nothing has been heard for 30 minutes. The last flight is
 * kept (gary.c saves it in flash) until the next one starts.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define GT_POINTS     240           /* track points kept per flight        */
#define GT_STEP_S     20            /* at most one point every 20 s        */
#define GT_FLYING_KT  25            /* faster than this, and not on the ground: flying */
#define GT_LANDED_S   180           /* slow or on the ground this long: landed   */
#define GT_LOST_S     1800          /* nothing heard this long: the flight is over */
#define GT_LIVE_S     600           /* "flying now" if airborne within 10 minutes */

typedef struct {
    int32_t  lat, lon;              /* 1e-5 degrees (about a metre)         */
    int16_t  alt_ft;                /* above sea level, feet                */
    uint16_t dt_s;                  /* seconds since the flight started (max 18 h) */
} gt_point_t;

typedef struct {
    uint32_t start, end;            /* UTC seconds: first and last position */
    uint32_t last_airborne;         /* UTC: the last position that was flying */
    uint16_t n;                     /* points in pts[]                      */
    uint8_t  source;                /* 0 adsb.fi, 1 OGN: where the last came from */
    uint8_t  over;                  /* 1: landed or lost                    */
    int32_t  max_alt_ft;
    gt_point_t pts[GT_POINTS];
} gt_flight_t;

typedef struct {
    uint32_t t;                     /* UTC seconds of the position          */
    double   lat, lon;
    int32_t  alt_ft;
    uint16_t gs_kt;
    bool     on_ground;             /* the aircraft says so (ADS-B)          */
    uint8_t  source;
} gt_fix_t;

/* Feed one position. Returns GT_NOTHING (not part of a flight), GT_MORE (the
 * flight went on) or GT_NEW (a new flight started with it). */
#define GT_NOTHING 0
#define GT_MORE    1
#define GT_NEW     2
int gt_feed(gt_flight_t *f, const gt_fix_t *x);

/* Is it flying now? (Also marks the flight over when it has gone quiet.) */
bool gt_live(gt_flight_t *f, uint32_t now);

/* The newest point, if any. */
bool gt_last(const gt_flight_t *f, double *lat, double *lon, int32_t *alt_ft);
