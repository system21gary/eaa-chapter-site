/*
 * ESP32 Plane Radar · traffic.h: the aircraft table and its helpers.
 * Ticket 07 (GJA-1014). One table for every data source (ADS-B now, OGN later),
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
    float    dist_nm;       /* from the radar centre (ticket 09 computes)  */
    uint16_t bearing_deg;   /* from the radar centre (ticket 09 computes)  */
} aircraft_t;

/* Fill 'out' with the demo traffic; returns how many aircraft. */
size_t traffic_demo(aircraft_t *out, size_t max);

/* Sort like the spec: flying first, then nearest first. */
void traffic_sort(aircraft_t *list, size_t n);

/* "GND", "4,500" or "FL080" into buf. */
void traffic_format_altitude(const aircraft_t *a, char *buf, size_t len);

/* -1 descending, 0 level, +1 climbing (more than 300 ft/min either way). */
int traffic_climb_sign(const aircraft_t *a);
