/*
 * ESP32 Plane Radar · routes.h: route lookups from hexdb.io, with a cache.
 * Ticket 14 (GJA-1021).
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
