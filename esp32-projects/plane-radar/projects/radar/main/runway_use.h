/*
 * ESP32 Plane Radar · runway_use.h: which runway is in use, seen from the traffic.
 * Ticket 24. Pure C: no LVGL, no network, so it is tested on a desktop
 * against real recorded traffic before it runs on the board.
 *
 * The wind says which runway SHOULD be in use (ticket 23). This says which
 * one IS: at Birmingham, with 170/04, they were landing on 33, with a
 * tailwind. Air traffic control keeps a runway while the tailwind is
 * small, so the two often differ for a while.
 *
 * How: an aircraft counts as a movement on runway "33" when, two positions
 * in a row, it is
 *   - ARRIVING: up to 6 nm before the threshold, on the extended
 *     centreline (a funnel: 1,000 ft either side at the threshold, wider
 *     further out), flying the runway's way (within 20 degrees), not
 *     climbing, and low enough for an approach (about 3 degrees, plus a
 *     margin); or
 *   - DEPARTING: over the runway or up to 4 nm beyond its end, on the
 *     centreline, flying its way, climbing, below 4,000 ft above the field.
 * On parallel runways the nearest centreline wins. Each aircraft counts
 * once in 5 minutes.
 *
 * Then the last 4 movements (in the last hour) vote. Two agree when they
 * go the same way (within 30 degrees: 27L and 27R agree). Most votes win.
 * A tie keeps the answer given before (JFK lands on 13L and 22L at once:
 * no flickering between them); with none before, the newest wins. So
 * after a change of runway, the new one wins on its third movement.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "airports.h"

#define RU_SEEN_MAX 8            /* movements kept: the newest 8      */
#define RU_VOTES    4            /* the newest 4 (in the last hour) vote */

typedef struct {                 /* the airport being watched          */
    char   code[8];
    double lat, lon;             /* the airport point: runway positions are from here */
    int    elev_ft;
    const runway_info_t *rwy;    /* its runways (RUNWAY_INFO + rwy_first) */
    size_t n;
} ru_field_t;

typedef struct {                 /* one aircraft in one poll            */
    const char *hex, *callsign;
    double lat, lon;
    int32_t alt_ft;              /* barometric                           */
    bool   on_ground;
    uint16_t gs_kt, track_deg;
    int16_t vrate_fpm;
    float  pos_age_s;            /* adsb.fi's seen_pos: repeated positions are nothing new */
} ru_input_t;

typedef struct {                 /* one movement seen                    */
    time_t when;
    bool   arrival;              /* true: landing; false: taking off     */
    uint8_t rwy;                 /* which runway at this airport (0..n-1) */
    uint8_t end;                 /* 0: the 'le' way (landing on "15"); 1: the 'he' way ("33") */
    char   name[4];              /* "33", "27L": the name of the end it uses */
    char   callsign[9];
} ru_seen_t;

typedef struct {
    char   code[8];              /* the airport                          */
    int    rwy;                  /* the winner's runway (0..n-1), or -1: none seen in the last hour */
    uint8_t end;                 /* ... and which way                    */
    uint16_t hdg;                /* the way they go, degrees true        */
    char   names[16];            /* "33", or "27L 27R" (parallels agree) */
    uint8_t votes, of;           /* "3 of the last 4"                    */
    time_t newest;               /* the newest movement, any runway      */
    ru_seen_t seen[RU_SEEN_MAX]; /* newest first                         */
    size_t n_seen;
} ru_result_t;

/* Start afresh at an airport: everything seen so far is forgotten. */
void ru_reset(const ru_field_t *field);

/* Feed one poll: every aircraft near the airport, and the time (UTC seconds). */
void ru_update(const ru_input_t *ac, size_t n, time_t now);

/* The answer as of 'now'. It remembers which way it said, for ties. */
void ru_get(ru_result_t *out, time_t now);
