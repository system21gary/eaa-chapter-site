/*
 * ESP32 Plane Radar · routes.h: route lookups from hexdb.io, with a cache.
 * Tickets 14 and 21 (GJA-1021, GJA-1028). Ticket 21: adsbdb.com when
 * hexdb.io doesn't know a callsign, the airline (by its 3 letters), and
 * counters, so Settings can say how lookups are going.
 *
 * Rules (from the spec):
 *  - One lookup per new callsign, never per poll: answers are kept in a cache
 *    (128 callsigns, in PSRAM), including "hexdb.io has no route".
 *  - Never look up privacy-blocked (PIA/LADD) aircraft: the caller doesn't ask.
 *  - Polite: at most one request a second, and a 30 s pause after an error.
 *  - If anything fails, the screen says "Route unknown". Never invent one.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "route_info.h"

/* Start the lookup task; it waits for 'online_bit' in 'net' before using the network. */
void routes_start(EventGroupHandle_t net, EventBits_t online_bit);

/* Please find this callsign's route (from any task; returns at once).
 * urgent = jump the queue (the aircraft you just tapped).               */
void routes_want(const char *callsign, bool urgent);

/* Copy what we know into 'out'. false = not looked up yet ("Looking up").
 * true with out->found == false = hexdb.io has no route for it.         */
bool routes_get(const char *callsign, route_t *out);

/* Goes up by one every time a lookup finishes: the screen checks it to
 * know when to redraw the detail pane.                                  */
uint32_t routes_version(void);

/* Ticket 21: the airline flying this callsign ("EZY12AB" -> easyJet).
 * false = not known (yet): asked for along with the route.               */
bool routes_airline(const char *callsign, airline_t *out);

typedef struct {
    uint32_t asked;          /* lookups made (routes and airlines)            */
    uint32_t found;          /* routes found: hexdb.io ...                     */
    uint32_t found_adsbdb;   /*   ... of which from adsbdb.com                 */
    uint32_t unknown;        /* "no route known" from both                     */
    uint32_t failed;         /* network trouble or a refusal (then: a pause)    */
    int      last_status;    /* the last failure's HTTP status (0: network)    */
    char     last_host[12];  /* "hexdb.io" or "adsbdb.com"                     */
} routes_stats_t;
void routes_stats(routes_stats_t *out);
