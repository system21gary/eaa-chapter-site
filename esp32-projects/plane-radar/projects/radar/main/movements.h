/*
 * ESP32 Plane Radar · movements.h: arrivals and departures, inferred.
 * Tickets 15 and 18 (GJA-1022, GJA-1025). Pure C: no LVGL, no network, so it is tested on a
 * desktop against real recorded traffic before it runs on the board.
 *
 * ADS-B has no "landed" or "took off" messages: we infer them from height,
 * distance, heading and what the aircraft did last poll. Each aircraft has
 * a small STATE MACHINE (the spec, part 5.5):
 *
 *   (seen) --route ends here, closing, < 50 nm or 30 min--> ARRIVING
 *   (seen) --< 15 nm, descending, < 6,000 ft above the field,
 *            heading for it, 2 polls in a row-----------------> LIKELY
 *   ARRIVING/LIKELY --on the ground within 3 nm----------------> LANDED  (ARR)
 *   ARRIVING/LIKELY --lost within 2 nm below 500 ft------------> LANDED  (ARR ~)
 *   on the ground at the field --climbing within 3 nm----------> DEPARTED (DEP)
 *   first seen low (< 2,000 ft, < 5 nm), route starts here----> DEPARTED (DEP)
 *
 * "Lost" means no NEW position for 30 s. adsb.fi keeps sending the last
 * position (with seen_pos counting up) for about a minute after the
 * receivers lose an aircraft, so a repeated old position counts as nothing
 * new. Found in a real recording: at Birmingham, arrivals are lost about
 * 0.7 nm out at a few hundred feet and are never reported on the ground.
 *
 * "Likely" is never dropped while the aircraft stays near (spec); it only
 * ends by landing, by being lost, or by going beyond 20 nm (a go-around
 * that flies away). Every inferred event is labelled as such.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define MV_TRACK_MAX   128       /* aircraft followed at once (ticket 21: 64 was too few at KLGA) */
#define MV_LOG_MAX     8         /* events kept: the spec shows the last 8 */
#define MV_ARRIVING_MAX 8        /* rows in the "Arriving" list           */
#define MV_DEPARTING_MAX 3       /* rows in the "Departing" list (Gary: 3) */

typedef struct {                 /* the airfield being watched */
    char  icao[5];
    double lat, lon;
    int   elev_ft;               /* from the AIP: EGBB is 339 ft          */
} mv_field_t;

typedef struct {                 /* one aircraft in one poll (from traffic.h) */
    const char *hex, *callsign, *reg, *type;
    double lat, lon;
    int32_t alt_ft;              /* barometric, as broadcast               */
    bool   on_ground;
    uint16_t gs_kt, track_deg;
    int16_t vrate_fpm;
    bool   blocked;              /* privacy: show "Blocked", not the tail  */
    float  pos_age_s;            /* how old the position already is (adsb.fi
                                  * "seen_pos"): adsb.fi keeps repeating the last
                                  * position for about a minute after losing an
                                  * aircraft, so this is how we notice "lost"  */
    const char *route_from;      /* ICAO, only if a route is known AND fits */
    const char *route_to;        /*   (else NULL)                           */
} mv_input_t;

typedef enum { MV_NONE, MV_ARRIVING, MV_LIKELY, MV_LANDED, MV_DEPARTED } mv_state_t;

typedef struct {
    time_t when;                 /* UTC seconds                              */
    bool   arrival;              /* true ARR, false DEP                      */
    bool   inferred;             /* "~": lost from view, not seen landing     */
    char   callsign[9], tail[10], type[34], other_end[5];   /* other_end "" if unknown */
    char   field[5];             /* where it happened ("EGBB"): the log is kept
                                  * when the airport changes (ticket 18)         */
} mv_event_t;

typedef struct {
    char   hex[7];               /* which aircraft (ticket 18: tap the row)   */
    char   callsign[9];
    bool   likely;               /* "Likely arrival" (no route needed)        */
    float  dist_nm;
    int    eta_min;              /* distance / ground speed: an estimate      */
    char   from[5];              /* origin ICAO if the route is known, else "" */
} mv_arriving_t;

/* Start afresh at a (new) airport. The aircraft are forgotten; the log of
 * events is kept, each tagged with its airport (ticket 18).               */
void mv_reset(const mv_field_t *field);

/* Feed one poll: every aircraft seen, and the time (UTC seconds). */
void mv_update(const mv_input_t *ac, size_t n, time_t now);

/* The newest events first; returns how many (up to MV_LOG_MAX). */
size_t mv_events(mv_event_t *out, size_t max);

/* Aircraft arriving now, soonest first; returns how many. */
size_t mv_arriving(mv_arriving_t *out, size_t max);

typedef struct {                 /* ticket 18: aircraft that have just left */
    char   hex[7];
    char   callsign[9];
    char   to[5];                /* destination ICAO if the route is known, else "" */
    float  dist_nm;              /* from the field                           */
    int32_t alt_ft;
} mv_departing_t;

/* Aircraft that departed and are still within 25 nm, newest departure
 * first, at most 'max' (older ones are knocked off). Returns how many.   */
size_t mv_departing(mv_departing_t *out, size_t max);

/* For tests and the log: what state is this aircraft in? */
mv_state_t mv_state_of(const char *hex);
