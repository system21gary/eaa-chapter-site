/*
 * ESP32 Plane Radar · traffic.c: fake traffic and the table helpers.
 * Tickets 07-17 (GJA-1014..1024). Callsigns and registrations are made up for
 * the demo. Since ticket 09, distance and bearing are computed from latitude
 * and longitude (geo.c), not typed in.
 */
#include "traffic.h"

#include "geo.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* hex, callsign, reg, type, lat, lon, alt, ground, gs, track, vrate,
 * dist and bearing (0: computed), squawk, blocked, position age, full type,
 * source and category (9 = jet, 8 = piston: FLARM's numbers).
 * Positions are made up but sensible: arrivals and departures around EGBB,
 * overflights higher up, one aircraft taxiing, one out of range at 25 nm,
 * and one squawking 7700 so you can see the emergency colour.            */
static const aircraft_t DEMO[] = {
    { "406a01", "EZY12AB", "G-EZAA", "A319", 52.420, -1.590,  4500, false, 210, 110,  1800, 0, 0, "4615" , false, 0, "AIRBUS A-319", AC_SOURCE_ADSB, 9 },
    { "406a02", "TOM7FD",  "G-TAWB", "B738", 52.520, -2.200, 12000, false, 320,  95, -1500, 0, 0, "4632" , false, 0, "BOEING 737-800", AC_SOURCE_ADSB, 9 },
    { "4ca103", "RYR4KM",  "EI-DCL", "B738", 52.850, -1.330, 35000, false, 460,  45,     0, 0, 0, "2201" , false, 0, "BOEING 737-800", AC_SOURCE_ADSB, 9 },
    { "406a04", "G-BSUD",  "G-BSUD", "C172", 52.300, -1.820,  2300, false,  95, 200,     0, 0, 0, "7000" , false, 0, "CESSNA 172 Skyhawk", AC_SOURCE_ADSB, 8 },
    { "896105", "UAE39",   "A6-EUA", "A388", 53.080, -2.300, 37000, false, 480, 330,     0, 0, 0, "2245" , false, 0, "AIRBUS A-380-800", AC_SOURCE_ADSB, 9 },
    { "406a06", "LOG82",   "G-LGNA", "SB20", 52.510, -1.800,  3000, false, 150, 150,  -900, 0, 0, "4651" , false, 0, "SAAB 2000", AC_SOURCE_ADSB, 9 },
    { "406a07", "EXS3NE",  "G-JZHB", "B738", 52.457, -1.756,     0, true,   12, 330,     0, 0, 0, "" , false, 0, "BOEING 737-800", AC_SOURCE_ADSB, 9 },
    { "484a08", "KLM39C",  "PH-EXA", "E190", 52.400, -1.180, 21000, false, 380,  95,  2200, 0, 0, "4620" , false, 0, "EMBRAER ERJ-190-100", AC_SOURCE_ADSB, 9 },
    { "406a09", "SHT8M",   "G-EUPA", "A319", 52.230, -1.620,  8000, false, 280, 330, -1800, 0, 0, "4607" , false, 0, "AIRBUS A-319", AC_SOURCE_ADSB, 9 },
    { "406a10", "BCS44",   "G-OBMS", "B752", 52.660, -1.610,  9500, false, 290, 200,  -700, 0, 0, "7700" , false, 0, "BOEING 757-200", AC_SOURCE_ADSB, 9 },
    { "406a11", "G-EGBB",  "G-EGBB", "PA28", 52.480, -1.930,  1800, false,  90, 270,   400, 0, 0, "7000" , false, 0, "PIPER PA-28 Cherokee", AC_SOURCE_ADSB, 8 },
    { "3c6a12", "DLH5MP",  "D-AIBA", "A319", 52.100, -1.400, 28000, false, 420, 140,  1200, 0, 0, "1000" , false, 0, "AIRBUS A-319", AC_SOURCE_ADSB, 9 },
};
#define DEMO_COUNT (sizeof(DEMO) / sizeof(DEMO[0]))

size_t traffic_demo(aircraft_t *out, size_t max)
{
    size_t n = DEMO_COUNT < max ? DEMO_COUNT : max;
    memcpy(out, DEMO, n * sizeof(aircraft_t));
    return n;
}

void traffic_compute_geometry(aircraft_t *list, size_t n, double centre_lat, double centre_lon)
{
    for (size_t i = 0; i < n; i++) {
        float d, b;
        geo_flat(centre_lat, centre_lon, list[i].lat, list[i].lon, &d, &b);
        list[i].dist_nm = d;
        list[i].bearing_deg = (uint16_t)((int)lroundf(b) % 360);
    }
}

bool traffic_is_emergency(const aircraft_t *a)
{
    return strcmp(a->squawk, "7500") == 0 || strcmp(a->squawk, "7600") == 0 || strcmp(a->squawk, "7700") == 0;
}

/* qsort compare: ground traffic after flying traffic, then by distance. */
static int compare_aircraft(const void *pa, const void *pb)
{
    const aircraft_t *a = pa, *b = pb;
    if (a->on_ground != b->on_ground) return a->on_ground ? 1 : -1;
    if (a->dist_nm < b->dist_nm) return -1;
    if (a->dist_nm > b->dist_nm) return 1;
    return 0;
}

void traffic_sort(aircraft_t *list, size_t n)
{
    qsort(list, n, sizeof(aircraft_t), compare_aircraft);
}

void traffic_format_altitude(const aircraft_t *a, char *buf, size_t len)
{
    if (a->on_ground) {
        snprintf(buf, len, "GND");
    } else if (a->alt_ft > TRANSITION_ALT_FT) {
        snprintf(buf, len, "FL%03ld", (long)((a->alt_ft + 50) / 100));   /* 12000 -> FL120 */
    } else if (a->alt_ft >= 1000) {
        snprintf(buf, len, "%ld,%03ld", (long)(a->alt_ft / 1000), (long)(a->alt_ft % 1000));  /* 4,500 */
    } else {
        snprintf(buf, len, "%ld", (long)a->alt_ft);
    }
}

int traffic_climb_sign(const aircraft_t *a)
{
    if (a->on_ground) return 0;
    if (a->vrate_fpm > 300) return 1;
    if (a->vrate_fpm < -300) return -1;
    return 0;
}
