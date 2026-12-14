/*
 * ESP32 Plane Radar · geo.h: distance and bearing between two positions.
 * Tickets 09 and 13 (GJA-1016, GJA-1020). Pure maths: no LVGL, no ESP-IDF, so it can be tested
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

/* The other way round (ticket 13): start at (lat, lon), go 'dist_nm' along
 * 'track_deg'. Flat-earth again: an aircraft covers a few miles at most
 * between two updates, where the error is far below a pixel.               */
void geo_move(double lat, double lon, float track_deg, float dist_nm,
              double *lat2, double *lon2);
