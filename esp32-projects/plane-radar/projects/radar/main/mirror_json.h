/*
 * ESP32 Plane Radar · mirror_json.h: the radar's picture, as data.
 * Ticket 21 (GJA-1028). Stage 3: the airline, airport names, does the route fit.
 * Ticket 23 (weather): the centre's METAR and TAF, and each runway's wind.
 * Ticket 24: the runway in use, and the movements it was worked out from.
 *
 * The board has no video output, so a big screen gets the data, not the
 * pixels: everything the radar draws, as JSON, for the mirror page
 * (mirror.html) to draw again at any size. Pure C, no ESP-IDF: tested on
 * a desktop like the parsers.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "airports.h"
#include "movements.h"
#include "route_info.h"
#include "runway_use.h"
#include "traffic.h"
#include "wx.h"

typedef struct {
    const aircraft_t *ac;          /* the table the radar shows, nearest first */
    size_t n;
    int64_t fix_age_ms;            /* how old the positions are; -1 = demo traffic */
    const char *selected;          /* hex of the aircraft selected on the board, or "" */
    const airport_t *centre;       /* with its runway diagram (RUNWAYS)           */
    const runway_t *runways;
    const airport_t *watched;      /* Movements' airport                          */
    bool linked;
    unsigned range_nm;
    uint8_t source;                /* 0 ADS-B, 1 OGN, 2 Both                     */
    bool sweep;
    uint8_t brightness;            /* not used by the page: for the curious       */
    const char *banner;            /* "" or what the board's banner says          */
    bool banner_warning;           /* amber rather than red                       */
    time_t now;                    /* UTC seconds; 0 if the clock isn't set yet  */
    int utc_offset_min;            /* the board's local time: UTC + this          */
    const char *zone_abbr;         /* "GMT", "BST", "EST"...                      */
    bool h12;                      /* the board's clock is 12-hour                */
    bool movements_ready;
    const mv_arriving_t *arr;  size_t n_arr;
    const mv_departing_t *dep; size_t n_dep;
    const mv_event_t *ev;      size_t n_ev;      /* newest first */
    const char *version;
    bool (*route)(const char *callsign, route_t *out);   /* routes_get; may be NULL */
    bool (*airline)(const char *callsign, airline_t *out);   /* stage 3: routes_airline; may be NULL */
    const wx_report_t *wx;         /* ticket 23: the centre's weather; NULL = none (yet) */
    float wx_dist_nm;              /* 0: its own report; else a stand-in this far away  */
    bool wx_none_near;             /* asked: no report within 50 nm                       */
    bool wx_awos;                  /* ticket 25: the airport's own AWOS                    */
    const char *wx_taf_from;       /*   with an AWOS: whose TAF it is ("" or NULL: none)   */
    float wx_taf_nm;               /*   and how far away                                   */
    const ru_result_t *use;        /* ticket 24: the runway in use here; NULL = nothing yet */
} mirror_state_t;

/* Write the JSON into out[max]. Returns its length, or 0 if it didn't fit
 * (out is then "{}" if there's room for that).                            */
size_t mirror_json(char *out, size_t max, const mirror_state_t *s);
