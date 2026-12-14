/*
 * ESP32 Plane Radar · weather.h: the radar airport's METAR and TAF.
 * Ticket 23 (weather); ticket 25 (the airport's own weather station).
 *
 * A background task asks aviationweather.gov (NOAA) for the airport's
 * latest METAR and TAF every 10 minutes, and straight away when the radar
 * moves. Most airports report every 30 or 60 minutes, so 10 minutes is
 * plenty (the site asks for no more than 100 requests a minute, from
 * everyone together, and a User-Agent of our own).
 *
 * No report of its own (a small airfield, or HOME)? The nearest airport
 * with one within 50 nm stands in, and the screen says which and how far:
 * honest, like "~" on the Movements board. Its weather is for guidance,
 * never a briefing.
 *
 * Ticket 25: an airport with its own weather station on the web (awos.h)
 * gets that instead, every minute: its own wind, not a neighbour's. The
 * TAF still comes from aviationweather.gov (an AWOS makes no forecast):
 * the screen says whose. If the AWOS stops (20 minutes with nothing
 * new), the METAR comes back, with the stand-in's name, as before.
 *
 * The screen task copies the latest with weather_get() and checks
 * weather_version() to know when to redraw: the network never touches LVGL.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "airports.h"
#include "wx.h"

#define WEATHER_NEAR_NM 50                 /* how far a stand-in may be */

typedef struct {
    char        code[8];                   /* the airport it's for: "EGBB" ("" = nothing yet)  */
    bool        have;                      /* a report to show                                  */
    float       dist_nm;                   /* from that airport to the station (0: its own)     */
    bool        none_near;                 /* asked: no report within WEATHER_NEAR_NM           */
    int64_t     fetched_us;                /* esp_timer time of the last good answer            */
    bool        awos;                      /* ticket 25: r is the airport's own AWOS            */
    char        taf_from[5];               /*   with an AWOS: whose TAF r.taf is ("" none)       */
    float       taf_nm;                    /*   and how far away it is                           */
    wx_report_t r;
} weather_t;

/* Start the task; it waits for 'online_bit' in 'net' before using the network. */
void weather_start(EventGroupHandle_t net, EventBits_t online_bit);

/* The airport to report on (the radar's centre). Fetches now if it changed. */
void weather_watch(const airport_t *a);

/* Copy the latest into *out (about 1.4 KB). */
void weather_get(weather_t *out);

/* Goes up by one whenever there is something new to show. */
uint32_t weather_version(void);

typedef struct {
    uint32_t asked;                        /* requests made                     */
    uint32_t failed;                       /* network trouble or a refusal      */
    int      last_status;                  /* the last failure's HTTP status     */
} weather_stats_t;
void weather_stats(weather_stats_t *out);
