/*
 * ESP32 Plane Radar · webconfig.h: the settings page, on your home network.
 * Tickets 19, 20 and 21 (GJA-1026, GJA-1027, GJA-1028).
 *
 * Once the radar is on your Wi-Fi, open http://<its IP address> (Settings
 * shows it) from a phone or PC on the same network. LAN only: a request
 * from any other network is refused. The page never touches the screen
 * itself: it hands the new settings to main.c, which applies them in the
 * LVGL task, exactly as the buttons do.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "airports.h"
#include "esp_http_server.h"

typedef struct {
    char    centre[8];        /* radar centre, an airport code ("EGBB")         */
    char    watched[8];       /* Movements' airport                              */
    bool    linked;           /* Movements follows the centre                    */
    uint8_t range_nm;         /* one of the radar's ranges                       */
    uint8_t brightness;       /* 20..100 %                                       */
    uint8_t night_from, night_to, night_pct;   /* dim from/to (hours), and how much */
    bool    night_off;        /* ticket 20: at night, screen off instead of dim  */
    uint8_t source;           /* 0 ADS-B, 1 OGN, 2 Both                          */
    uint8_t zone;             /* index into the time zones                       */
    bool    h12;              /* 12-hour clock                                   */
    bool    sweep;            /* sweep on                                        */
    bool    ogn_unnamed;      /* show gliders we may not name                    */
    char    wifi[33];         /* the Wi-Fi in use (shown only)                   */
    bool    home_set;         /* a home position, centred on as "HOME"           */
    float   home_lat, home_lon;
    uint8_t site;             /* 0: keep; n: site profile n-1 (centre + clock)    */
} radar_config_t;

typedef struct {
    void (*get)(radar_config_t *out);          /* read the current settings */
    void (*set)(const radar_config_t *in);     /* apply (main posts it to the LVGL task) */
    const char *const *zone_names;  size_t zones;
    const uint8_t *ranges;          size_t nranges;
    const char *const *site_names;  size_t sites;   /* "Birmingham (EGBB, UK time)"... */
    const airport_t *(*find)(const char *code);     /* airport_find, plus "HOME" */
} webconfig_t;

/* Start the page (call once, when Wi-Fi has an address). */
void webconfig_start(const webconfig_t *cfg);

/* Ticket 21: other pages on the same web server (the radar mirror). */
httpd_handle_t webconfig_server(void);            /* NULL until started */
bool webconfig_allow(httpd_req_t *req);           /* home network? if not: 403 sent, false */
