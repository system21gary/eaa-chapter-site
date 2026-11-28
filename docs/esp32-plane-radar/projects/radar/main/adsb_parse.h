/*
 * ESP32 Plane Radar · adsb_parse.h: adsb.fi JSON -> aircraft table.
 * Ticket 12 (GJA-1019). Pure C plus cJSON: no Wi-Fi, no LVGL, so it is
 * tested on a desktop with the same files as the Node prototype.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "traffic.h"

typedef struct {
    size_t  records;        /* aircraft in the response                    */
    size_t  no_position;    /* skipped: no lat/lon yet                     */
    size_t  blocked;        /* privacy-blocked (PIA/LADD)                  */
    size_t  dropped;        /* didn't fit in 'max'                         */
    int64_t now_ms;         /* adsb.fi's clock when it answered            */
} adsb_stats_t;

/* Parse 'len' bytes of an adsb.fi v3 response into out[0..max). Distances are
 * NOT computed here (traffic_compute_geometry does that). Returns how many
 * aircraft were stored, or -1 if the text is not valid JSON.               */
int adsb_parse(const char *json, size_t len, aircraft_t *out, size_t max, adsb_stats_t *stats);
