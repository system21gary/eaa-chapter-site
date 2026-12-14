/*
 * ESP32 Plane Radar · metar.h: read a METAR yourself, from its text.
 * Ticket 25 (the airport's own weather station).
 *
 * Until now aviationweather.gov did the reading: it sends each report
 * already decoded into JSON. An airport's own AWOS (automated weather
 * station) only gives us the text, the way a pilot sees it:
 *
 *   METAR K5B2 142229Z AUTO 00000KT 5SM OVC014 09/09 A2988
 *         |    |       |    |       |   |      |     altimeter, inches (Q1019: hPa)
 *         |    |       |    |       |   |      temperature/dew point, C (M = minus)
 *         |    |       |    |       |   cloud: amount and height in hundreds of feet
 *         |    |       |    |       visibility: miles (SM) or metres (9999: 10 km+)
 *         |    |       |    wind: from 000 degrees TRUE at 00 kt (G: gusts)
 *         |    |       an automatic station, no observer
 *         |    day 14, 22:29 UTC (Z)
 *         the station
 *
 * metar_parse() turns that into the same wx_report_t that wx.c makes from
 * aviationweather.gov's JSON, so everything after it (runways, the screen,
 * the mirror) needs no change. It was checked against aviationweather.gov's
 * own decoding of 14,224 real reports from around the world (the lesson
 * lists every difference and why). Pure C: tested on a desktop.
 *
 * It reads up to "RMK" (remarks) or a forecast trend (NOSIG, BECMG, TEMPO)
 * and skips groups it doesn't need (runway visual range, variable wind
 * directions, recent weather...). Groups it can't read are left out, never
 * guessed: an odd report gives fewer fields, not wrong ones.
 */
#pragma once
#include <stdbool.h>
#include <time.h>

#include "wx.h"

/* Read 'raw' into *out (lat and lon are left 0: the caller knows where the
 * station is). 'now' (UTC) turns "day 14, 22:29" into a full date: the
 * latest such time not more than an hour ahead of now. now = 0 (the clock
 * isn't set yet): obs = 0, "not known".
 * false if it isn't a METAR: no station, or no day and time.             */
bool metar_parse(const char *raw, time_t now, wx_report_t *out);

/* VFR, MVFR, IFR or LIFR from the ceiling (the lowest broken or overcast
 * layer, or the vertical visibility) and the visibility, as
 * aviationweather.gov works it out. UNKNOWN without a visibility.        */
wx_cat_t metar_category(const wx_report_t *w);
