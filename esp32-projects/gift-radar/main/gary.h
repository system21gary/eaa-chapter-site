/*
 * Mom's Radar · gary.h: where is Gary? Two aircraft, two sources.
 *
 *  - N40CQ, a Pipistrel Sinus motor-glider (ICAO a4aa89): ADS-B, from adsb.fi.
 *  - N177RF, a Standard Cirrus glider (ICAO a134ab): its OGN trackers, from
 *    the Open Glider Network. Also looked for on adsb.fi, which costs nothing.
 *
 * adsb.fi: adsb.c asks for both by their ICAO address every 30 s, between
 * its radar fetches (one request at a time: adsb.fi allows one a second),
 * and hands what it finds to gary_take_adsb().
 *
 * OGN: once a day the Devices Database (ddb.glidernet.org) is asked for
 * every device registered to N177RF (on 15 Dec 2026: four OGN trackers,
 * 830C7C, 9DC560, B67161 and C622A0; up to 8 are followed). A task keeps
 * one connection to aprs.glidernet.org with a "buddy" filter for those
 * IDs only, anywhere in the world. A tracker added or swapped in the DDB
 * is picked up the next day, without a new build. The answer is kept in
 * flash for after a restart.
 *
 * OGN's rules, kept: a beacon with its no-tracking or stealth bit is
 * ignored; a device marked tracked=N is never listened for; until the
 * DDB's first answer, nothing from OGN is used. identified=N: shown
 * without its registration.
 *
 * Each aircraft's last flight is kept in flash (NVS), so the map still
 * shows it after a power cut. The board can't know about a flight made
 * while it was switched off.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "gary_track.h"
#include "traffic.h"

#define GARY_N 2                          /* N40CQ, N177RF */
#define GARY_ADSB_HEXES "a4aa89,a134ab"   /* for adsb.fi's /v2/hex/ */

#define GARY_NO_TRK 0xFFFF

typedef struct {
    const char *reg;                      /* "N40CQ"                          */
    const char *what;                     /* "Pipistrel", "glider"            */
    bool        named;                    /* may we show the registration?    */
    bool        live;                     /* flying now                       */
    uint32_t    seen;                     /* UTC: last position of any kind (0 never) */
    bool        seen_ground;              /*   ... was it on the ground?       */
    double      seen_lat, seen_lon;
    uint16_t    seen_kt;                  /*   ... its ground speed, knots (0 not known) */
    uint16_t    seen_trk;                 /*   ... its track, degrees true (GARY_NO_TRK not known) */
    gt_flight_t flight;                   /* the current or last flight       */
} gary_ac_t;

typedef struct {
    gary_ac_t ac[GARY_N];
    bool      demo;                       /* ac[0]'s flight is pretend (the settings page) */
    bool      test;                       /* ac[0] is another aircraft, as a test (gary_test) */
} gary_t;

void gary_start(EventGroupHandle_t net, EventBits_t online_bit);

/* From adsb.c: what adsb.fi said about the two (n may be 0). */
void gary_take_adsb(const aircraft_t *a, size_t n);

/* A copy for the screen (about 6 KB: put it in PSRAM). */
void gary_get(gary_t *out);
uint32_t gary_version(void);              /* changes when there's something new */

/* Which aircraft to talk about: a live one (the newest if both are),
 * else the one with the newest flight; -1 if none ever flew. During a
 * test, only the test aircraft (0), and -1 until it has flown.       */
int gary_pick(const gary_t *g);

typedef struct {
    bool     ogn_connected;
    uint32_t ogn_lines, ogn_fixes;        /* lines from the server; positions of ours */
    int8_t   ddb_ok;                      /* -1 not asked yet, 0 failed, 1 answered */
    uint8_t  ddb_listed;                  /* N177RF's devices in the DDB      */
    uint8_t  ddb_tracked;                 /* of those, how many may be shown  */
    uint32_t adsb_asked, adsb_fixes;
} gary_stats_t;
void gary_stats(gary_stats_t *out);

/* The settings page's "Pretend Gary is flying": a made-up flight round
 * Saratoga County Airport (5B2) for 3 minutes, as N40CQ. Never saved;
 * the real last flight comes back afterwards.                         */
void gary_demo(void);

/* The settings page's test: follow another aircraft (its ICAO hex, e.g.
 * "a1a87e") in N40CQ's place for an hour, as if it were Gary: the map,
 * the words and "Gary is flying!" all work as for real. Never saved; the
 * real N40CQ and its last flight come back afterwards. "" stops it now.
 * false if the hex isn't six hex digits.                              */
bool gary_test(const char *hex);
void gary_test_status(char hex[7], uint32_t *minutes_left);   /* "" when none */

/* What the test has heard of its aircraft, in words for the screen and
 * the settings page: "Not heard yet...", "On the ground...", "Flying...". */
void gary_test_words(const gary_t *g, char *out, size_t len);
void gary_test_heard(char *out, size_t len);              /* the same, now (for the settings page) */

/* Poll adsb.fi often (every 10 s, not 30)? While either aircraft is
 * flying, or a test aircraft is followed (adsb.c).                   */
bool gary_poll_fast(void);

/* What adsb.c asks adsb.fi for: "a4aa89,a134ab", plus a test aircraft. */
void gary_hexes(char *out, size_t len);
