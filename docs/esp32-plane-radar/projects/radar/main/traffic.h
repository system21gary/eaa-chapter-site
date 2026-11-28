/*
 * ESP32 Plane Radar · traffic.h: the aircraft table and its helpers.
 * Tickets 07-17 (GJA-1014..1024). One table for every data source (ADS-B now, OGN later),
 * as the spec asks. For now it is filled with fake "DEMO" traffic around EGBB.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TRAFFIC_MAX 30              /* spec: cap the list at 30 aircraft */

/* Below this, altitudes show in feet ("4,500"); above it, as flight levels
 * ("FL080"). UK: around Birmingham it is normally 6,000 ft (US: 18,000 ft).
 * Confirm against the UK AIP for EGBB. */
#define TRANSITION_ALT_FT 6000

#define AC_SOURCE_ADSB 0    /* adsb.fi                                       */
#define AC_SOURCE_OGN  1    /* the Open Glider Network (FLARM, OGN trackers)  */

typedef struct {
    char     hex[7];        /* ICAO 24-bit address, e.g. "406a3f"           */
    char     callsign[9];   /* e.g. "EZY12AB" (or the registration for GA)  */
    char     reg[10];       /* registration, e.g. "G-EZAA"                  */
    char     type[5];       /* ICAO type code, e.g. "A319"                  */
    double   lat, lon;      /* position, degrees                           */
    int32_t  alt_ft;        /* barometric altitude, feet                   */
    bool     on_ground;     /* ADS-B sends "ground" instead of a number    */
    uint16_t gs_kt;         /* ground speed, knots                         */
    uint16_t track_deg;     /* track over the ground, degrees true         */
    int16_t  vrate_fpm;     /* climb (+) or descent (-), feet per minute   */
    float    dist_nm;       /* from the radar centre (traffic_compute_geometry) */
    uint16_t bearing_deg;   /* from the radar centre, degrees true              */
    char     squawk[5];     /* transponder code, e.g. "7000"; "" if unknown     */
    bool     blocked;       /* PIA/LADD privacy: never show the registration    */
    float    pos_age_s;     /* how old the position already was when fetched     *
                             * (adsb.fi "seen_pos"); ticket 13 moves it on from there */
    char     desc[34];      /* full type, e.g. "BOEING 737-800" ("" if unknown);  *
                             * adsb.fi sends it, so no extra lookup (ticket 14)     */
    uint8_t  source;        /* AC_SOURCE_ADSB or AC_SOURCE_OGN (ticket 17)      */
    uint8_t  category;      /* FLARM's numbers: 1 glider, 2 tug, 3 helicopter,   *
                             * 8 powered, 9 jet; 0 unknown (ticket 17)           */
} aircraft_t;

/* Fill 'out' with the demo traffic (used until live data arrives); returns how many. */
size_t traffic_demo(aircraft_t *out, size_t max);

/* Work out every aircraft's distance and bearing from the radar centre. */
void traffic_compute_geometry(aircraft_t *list, size_t n, double centre_lat, double centre_lon);

/* Squawking 7500 (hijack), 7600 (radio failure) or 7700 (emergency)? */
bool traffic_is_emergency(const aircraft_t *a);

/* Sort like the spec: flying first, then nearest first. */
void traffic_sort(aircraft_t *list, size_t n);

/* "GND", "4,500" or "FL080" into buf. */
void traffic_format_altitude(const aircraft_t *a, char *buf, size_t len);

/* -1 descending, 0 level, +1 climbing (more than 300 ft/min either way). */
int traffic_climb_sign(const aircraft_t *a);
