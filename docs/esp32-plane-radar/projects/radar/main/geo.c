/*
 * ESP32 Plane Radar · geo.c. Ticket 09 (GJA-1016).
 */
#include "geo.h"

#include <math.h>

#define DEG2RAD  (M_PI / 180.0)
#define EARTH_NM 3440.065            /* mean Earth radius in nautical miles */

/* One minute of latitude is one nautical mile, everywhere. A minute of
 * longitude shrinks towards the poles: multiply by cos(latitude).
 * At Birmingham (52.45 N) one degree east is 60 x 0.61 = 36.5 nm.        */
void geo_flat(double lat0, double lon0, double lat, double lon,
              float *dist_nm, float *bearing_deg)
{
    double east  = (lon - lon0) * 60.0 * cos(lat0 * DEG2RAD);
    double north = (lat - lat0) * 60.0;
    double b = atan2(east, north) / DEG2RAD;      /* 0 = north, clockwise */
    if (b < 0) b += 360.0;
    *dist_nm = (float)hypot(east, north);
    *bearing_deg = (float)b;
}

void geo_great_circle(double lat0, double lon0, double lat, double lon,
                      float *dist_nm, float *bearing_deg)
{
    double p1 = lat0 * DEG2RAD, p2 = lat * DEG2RAD, dl = (lon - lon0) * DEG2RAD;
    double h = sin((p2 - p1) / 2) * sin((p2 - p1) / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    double b = atan2(sin(dl) * cos(p2), cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl)) / DEG2RAD;
    if (b < 0) b += 360.0;
    *dist_nm = (float)(2 * asin(sqrt(h)) * EARTH_NM);
    *bearing_deg = (float)b;
}
