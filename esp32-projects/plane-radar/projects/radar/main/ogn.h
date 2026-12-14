/*
 * ESP32 Plane Radar · ogn.h: gliders from the Open Glider Network.
 * Ticket 17 (GJA-1024).
 *
 * A task keeps one TCP connection to aprs.glidernet.org:14580 (ticket 16):
 * read-only login, a 100 km filter around the watched airfield, a "#"
 * keep-alive every 4 minutes, and a fresh connection if nothing arrives for
 * a minute (backing off 5, 10, 20 ... 60 s). Each line goes through
 * ogn_parse.c; aircraft are kept in a small table (dropped after 60 s).
 *
 * Privacy (the spec, and OGN's rules): an aircraft is shown only when
 *  - its own no-tracking / stealth bits are clear, and
 *  - the Devices Database has answered (ddb.c), and doesn't say tracked=N.
 * identified=N, or not registered: shown without a name.
 * OGADSB lines (ordinary ADS-B relayed by OGN) are public, like adsb.fi.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "airports.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "traffic.h"

typedef struct {
    bool     connected;
    uint32_t lines, aircraft_beacons;
    uint32_t heard;             /* aircraft in the table now               */
    uint32_t shown, hidden;     /* in the last snapshot: shown / held back */
    char     watched_rx[10];    /* the receiver named like the field: "EGBB", "5B2" */
    int64_t  watched_rx_us;     /* when we last heard from it (0 = never)  */
} ogn_status_t;

void ogn_start(EventGroupHandle_t net, EventBits_t online_bit);

/* Listen around this airfield (100 km); off = disconnect (ADS-B-only mode). */
void ogn_watch(const airport_t *field);
void ogn_enable(bool on);

/* Ticket 19: show aircraft the rules allow but can't name ("Glider")?
 * true by default; the settings page can hide them.                     */
void ogn_show_unnamed(bool show);

/* Aircraft fit to show right now (privacy applied), as aircraft_t with
 * source AC_SOURCE_OGN. Returns how many were written (up to max).        */
size_t ogn_snapshot(aircraft_t *out, size_t max);

void ogn_status(ogn_status_t *out);
