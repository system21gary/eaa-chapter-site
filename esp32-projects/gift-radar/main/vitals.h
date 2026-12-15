/*
 * ESP32 Plane Radar · vitals.h: how the board itself is doing (version 1.0).
 *
 * For long runs (48 hours and more): uptime, memory now and at its lowest,
 * the Wi-Fi, when each data source last delivered, and one memory sample an
 * hour for the last 48 hours. A slow leak shows as "lowest" creeping down hour
 * after hour; a feed that quietly stopped shows as a growing age.
 *
 * Pure C, no ESP-IDF (so it is tested on a PC too): the screen task fills in
 * a vitals_t (ui_system.c), vitals_json() writes it down, and mirror.c
 * serves it as /health.json and the page that shows it at /health.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VITALS_HOURS 48          /* history: one sample an hour */
#define VITALS_FEEDS 6

typedef struct {
    uint32_t up_min;             /* minutes since the start, when taken            */
    uint16_t ram_kb;             /* internal RAM free now                          */
    uint16_t ram_low_kb;         /*   ... the lowest it has been since the start   */
    uint16_t ram_big_kb;         /*   ... the largest single block free            */
    uint16_t psram_kb, psram_low_kb;
    int8_t   rssi;               /* Wi-Fi signal, dBm; 0 = not connected           */
} vitals_sample_t;

typedef struct {
    const char *name;            /* "adsb.fi"                                      */
    int32_t  age_s;              /* since its last good data; -1 = none yet        */
    uint32_t ok, failed;         /* counts, where the module keeps them            */
    const char *state;           /* a few words: "live", "off", "not connected"... */
} vitals_feed_t;

typedef struct {
    const char *version;         /* "1.0"                                          */
    uint32_t up_s;
    uint32_t starts;             /* how many times it has started, ever (NVS)      */
    const char *last_restart;    /* why it restarted last time; "" = a normal start */
    uint32_t wifi_drops;         /* since this start                               */
    const char *place;           /* the radar's centre: "EGBB"                     */
    vitals_sample_t now;
    vitals_feed_t feeds[VITALS_FEEDS];
    size_t n_feeds;
    const vitals_sample_t *hist; /* oldest first                                   */
    size_t n_hist;
} vitals_t;

/* Write it as JSON into out (NUL-terminated). Returns the length, or 0 if it
 * didn't fit (out is then "{}" when len allows).                           */
size_t vitals_json(char *out, size_t len, const vitals_t *v);

/* The hourly history: a ring of the last VITALS_HOURS samples. */
typedef struct {
    vitals_sample_t s[VITALS_HOURS];
    size_t n, next;
} vitals_hist_t;

void vitals_hist_add(vitals_hist_t *h, const vitals_sample_t *s);
size_t vitals_hist_get(const vitals_hist_t *h, vitals_sample_t *out);   /* oldest first; returns how many */
