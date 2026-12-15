/*
 * Mom's Radar · traffic.c (from Plane Radar 1.0, tickets 07-17): the
 * aircraft table's helpers. Distance and bearing come from latitude and
 * longitude (geo.c).
 */
#include "traffic.h"

#include "geo.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
