/*
 * Mom's Radar · ogn_parse.h: read one OGN APRS line (from Plane Radar 1.0,
 * ticket 17; gary.c uses it for N177RF's trackers). Pure C: tested on a desktop against ogn.mjs (ticket
 * 16) on every line of fixtures/ogn-sample.txt before it ran on the board.
 *
 * An aircraft line looks like this (spec: OGN-flavoured APRS, OGN wiki):
 *   FLRDDE626>OGFLR,qAS,EGHL:/074548h5111.32N/00102.04W'086/007/A=000607 !W52! id0ADDE626 -019fpm +0.0rot 5.5dB
 *   name      to     heard by  time   latitude  longitude crs/spd altitude  precision  flags+address climb turn signal
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { OGN_OTHER, OGN_SERVER, OGN_RECEIVER, OGN_RECEIVER_STATUS, OGN_AIRCRAFT } ogn_kind_t;

/* Aircraft types (FLARM's numbers, 0..15) we name on screen. */
#define OGN_TYPE_GLIDER     1
#define OGN_TYPE_TOW        2
#define OGN_TYPE_HELICOPTER 3
#define OGN_TYPE_POWERED    8
#define OGN_TYPE_JET        9

typedef struct {
    ogn_kind_t kind;
    char   name[10];          /* sender: "FLRDDE626" or a receiver "EGBB"      */
    char   tocall[10];        /* "OGFLR", "OGNAVI", "OGADSB", "APRS"...        */
    char   receiver[10];      /* aircraft: heard by ("EGHL"); "" if none       */
    double lat, lon;          /* degrees                                       */
    int32_t alt_ft;           /* above sea level (GPS)                         */
    bool   has_course;
    uint16_t track_deg, speed_kt;
    uint32_t hhmmss;          /* time of the fix, UTC, e.g. 74548 = 07:45:48   */
    bool   has_id;
    char   address[7];        /* "DDE626"                                      */
    uint8_t type;             /* 0..15, OGN_TYPE_...                           */
    uint8_t addr_type;        /* 0 random, 1 ICAO, 2 FLARM, 3 OGN              */
    bool   stealth, notrack;  /* privacy bits: never show if set               */
    int16_t climb_fpm;
    float  turn_rot;
    char   callsign[9];       /* OGADSB only: the ADS-B callsign ("A3:EZY64VV") */
} ogn_beacon_t;

/* Parse one line (without the newline). Returns the kind; fills 'out'. */
ogn_kind_t ogn_parse_line(const char *line, ogn_beacon_t *out);

