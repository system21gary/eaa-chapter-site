/*
 * ESP32 Plane Radar · traffic.c: fake traffic and the table helpers.
 * Ticket 07 (GJA-1014). The callsigns and registrations are made up for the
 * demo; distances and bearings are typed in here, and computed for real from
 * latitude/longitude in ticket 09.
 */
#include "traffic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* hex, callsign, reg, type, lat, lon, alt, ground, gs, track, vrate, dist, bearing */
static const aircraft_t DEMO[] = {
    { "406a01", "EZY12AB", "G-EZAA", "A319", 52.42, -1.66, 4500,  false, 210, 120,  1800,  6.2, 120 },
    { "406a02", "TOM7FD",  "G-TAWB", "B738", 52.53, -2.20, 12000, false, 320, 100, -1500, 18.4, 285 },
    { "4ca103", "RYR4KM",  "EI-DCL", "B738", 52.85, -1.32, 35000, false, 460,  45,     0, 31.0,  40 },
    { "406a04", "G-BSUD",  "G-BSUD", "C172", 52.30, -1.82, 2300,  false,  95, 200,     0,  9.8, 200 },
    { "896105", "UAE39",   "A6-EUA", "A388", 53.08, -2.30, 37000, false, 480, 330,     0, 44.0, 330 },
    { "406a06", "LOG82",   "G-LGNA", "SB20", 52.51, -1.80, 3000,  false, 150, 150,  -900,  4.1, 330 },
    { "406a07", "EXS3NE",  "G-JZHB", "B738", 52.46, -1.76, 0,     true,   12, 330,     0,  0.8, 300 },
    { "484a08", "KLM39C",  "PH-EXA", "E190", 52.40, -1.18, 21000, false, 380,  95,  2200, 22.5,  95 },
    { "406a09", "SHT8M",   "G-EUPA", "A319", 52.23, -1.62, 8000,  false, 280, 330, -1800, 14.0, 150 },
    { "406a10", "BCS44",   "G-OBMS", "B752", 52.66, -1.61, 9500,  false, 290, 200,  -700, 13.4,  22 },
    { "406a11", "G-EGBB",  "G-EGBB", "PA28", 52.48, -1.93, 1800,  false,  90, 270,   400,  7.1, 282 },
    { "3c6a12", "DLH5MP",  "D-AIBA", "A319", 52.10, -1.40, 28000, false, 420, 140,  1200, 24.3, 150 },
};
#define DEMO_COUNT (sizeof(DEMO) / sizeof(DEMO[0]))

size_t traffic_demo(aircraft_t *out, size_t max)
{
    size_t n = DEMO_COUNT < max ? DEMO_COUNT : max;
    memcpy(out, DEMO, n * sizeof(aircraft_t));
    return n;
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
