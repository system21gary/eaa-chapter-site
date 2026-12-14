/*
 * ESP32 Plane Radar · ogn_parse.h: read one OGN APRS line.
 * Ticket 17 (GJA-1024). Pure C: tested on a desktop against ogn.mjs (ticket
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

/* --- Who it is, and may we show it? (the OGN Devices Database, ddb.c) --- */
typedef enum { OGN_ID_UNKNOWN, OGN_ID_NOT_LISTED, OGN_ID_LISTED } ogn_id_state_t;
typedef struct {
    ogn_id_state_t state;        /* UNKNOWN = the DDB hasn't answered yet    */
    bool  tracked, identified;   /* LISTED only                              */
    char  cn[4];                 /* competition number, e.g. "GFQ"           */
    char  registration[10];      /* e.g. "VH-GFQ"                             */
    char  model[24];             /* e.g. "ASK-21"                             */
} ogn_identity_t;

/* The privacy rules in one place (spec, and OGN's opt-out rules):
 *  - no-tracking or stealth bit set: never shown
 *  - OGADSB (ADS-B relayed by OGN): public, shown, named by its callsign
 *  - DDB not answered yet: not shown yet (fail safe)
 *  - DDB tracked=N: never shown
 *  - DDB identified=N, or not registered: shown, without a name
 *  - otherwise named: competition number, else registration, else address
 * Returns false if it must not be shown. Otherwise writes the label (a type
 * word such as "Glider" when unnamed) and sets *named.                  */
bool ogn_present(const ogn_beacon_t *b, const ogn_identity_t *id, char *label, size_t len, bool *named);

/* "Glider", "Tug", "Heli", "Powered", "Jet" or "Aircraft". */
const char *ogn_type_name(uint8_t type);
