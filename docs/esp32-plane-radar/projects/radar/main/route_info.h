/*
 * ESP32 Plane Radar · route_info.h: what we know about a flight's route.
 * Ticket 14 (GJA-1021). Pure C (plus cJSON): no LVGL, no Wi-Fi, so all of it
 * can be tested on a desktop computer.
 *
 * Routes come from hexdb.io, looked up by callsign. ADS-B itself carries no
 * route, and route databases can be out of date (airlines reuse callsigns),
 * so route_fits() checks a route against where the aircraft actually is.
 * If it doesn't fit, the radar says "Route unknown": it never guesses.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char  icao[5];          /* "EGBB"                                   */
    char  iata[4];          /* "BHX"; "" if the airport has none          */
    char  name[32];         /* short and plain: "Birmingham", "Malaga"     */
    float lat, lon;         /* degrees                                    */
} route_airport_t;

typedef struct {
    char            callsign[9];
    bool            found;  /* false: hexdb.io has no route for this callsign */
    route_airport_t from, to;
} route_t;

/* Worth asking about? Airline-style callsigns only: three letters, then a
 * digit, then up to four letters or digits ("EZY12AB", "BAW1"). Not
 * registrations ("GBSUD", "G-BSUD") or anything with spaces.            */
bool route_callsign_ok(const char *callsign);

/* Read a hexdb.io /api/v2/routes/{callsign} reply (HTTP 200) into 'out'.
 * Returns false if it isn't the JSON we expect.                         */
bool route_parse(const char *json, size_t len, route_t *out);

/* How far (nm) the aircraft is from the great-circle line between the two
 * airports, and how far it is beyond either end (0 if between them).    */
void route_offset(const route_t *r, double lat, double lon, float *off_line_nm, float *beyond_nm);

/* Does the route fit where the aircraft is? Within 50 nm of the line, or 5%
 * of the route's length for long flights (they follow airways and ocean
 * tracks), and no more than 50 nm past either end. From 122 real routes
 * around Birmingham: the ones this rejects were clearly wrong.          */
bool route_fits(const route_t *r, double lat, double lon);

/* Tidy an airport name for a small screen: accents to plain letters (the
 * font is ASCII only), and drop "International", "Airport" and anything in
 * brackets. "Malaga-Costa del Sol Airport" -> "Malaga-Costa del Sol".   */
void route_short_name(const char *name, char *out, size_t len);
