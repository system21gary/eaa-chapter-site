/*
 * ESP32 Plane Radar · awos.h: an airport's own weather station.
 * Ticket 25.
 *
 * Small airfields often have an AWOS (Automated Weather Observing System)
 * that measures every minute and reads it out on the radio, but sends
 * nothing to aviationweather.gov. Some put it on a web page too. Saratoga
 * County (5B2) does, through its maker, SAI: the page asks
 * webgetjson.php every 6 seconds for about 1.4 KB of JSON, and in it is a
 * METAR made fresh each minute:
 *
 *   "metar": "METAR K5B2 142229Z AUTO 00000KT 5SM  OVC014 09/09  A2988 A02 P0000"
 *
 * We read only that line (metar.c), once a minute. The JSON's other
 * fields are for the page's dials, and its "timestamp" comes from the
 * server's clock, which was 14 hours out: the METAR's own time is right.
 * Not a published service, and "advisory use only": for interest, never a
 * briefing. Missing values come as M ("MMMMMKT", "09/MM"): a minute with
 * no wind isn't used, the last good one stays.
 *
 * To add another airport, add a line to AWOS_SITES in awos.c: its code in
 * the radar's airport table and the address its page gets its data from
 * (the browser's developer tools, Network tab, show it).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "wx.h"

#define AWOS_EVERY_S 60                   /* it measures every minute    */
#define AWOS_FRESH_S (20 * 60)            /* older than this: not used   */

/* The feed for this airport ("5B2"), or NULL if it has none we know. */
const char *awos_url(const char *code);

/* Read a webgetjson.php reply into *out ('now' as metar_parse()).
 * false if it isn't the JSON we expect, has no METAR, or the METAR has no
 * wind (an "M" minute): then keep the last one.                        */
bool awos_parse(const char *json, size_t len, time_t now, wx_report_t *out);
