/*
 * ESP32 Plane Radar · geo.h: distance and bearing between two positions.
 * Ticket 09 (GJA-1016). Pure maths: no LVGL, no ESP-IDF, so it can be tested
 * on any computer with an ordinary C compiler.
 */
#pragma once

/* Quick "flat-earth" method used by the radar. Within 100 nm the error is a
 * small fraction of a mile, far less than one pixel at any of our ranges.  */
void geo_flat(double lat0, double lon0, double lat, double lon,
              float *dist_nm, float *bearing_deg);

/* Exact great-circle method, used to check geo_flat (ForeFlight agrees). */
void geo_great_circle(double lat0, double lon0, double lat, double lon,
                      float *dist_nm, float *bearing_deg);
