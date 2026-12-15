/*
 * Mom's Radar · webconfig.h: the settings page, on the home network.
 * From Plane Radar 1.0 (tickets 19, 20, 21), with only what the gift has.
 *
 * Once the radar is on the Wi-Fi, open http://mumsradar.local/ (or its IP
 * address, from the router's list) from a phone or PC on the same network.
 * LAN only: a request from any other network is refused. The page never
 * touches the screen itself: it hands the new settings to main.c, which
 * applies them in the LVGL task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_http_server.h"

typedef struct {
    uint8_t range_nm;         /* one of the radar's ranges                       */
    uint8_t brightness;       /* 20..100 %                                       */
    uint8_t night_from, night_to, night_pct;   /* night clock from/to (hours), and how bright */
    bool    h12;              /* 12-hour clock                                   */
    bool    sweep;            /* sweep on                                        */
    char    wifi[33];         /* the Wi-Fi in use (shown only)                   */
} moms_config_t;

typedef struct {
    void (*get)(moms_config_t *out);           /* read the current settings */
    void (*set)(const moms_config_t *in);      /* apply (main posts it to the LVGL task) */
    const uint8_t *ranges;          size_t nranges;
    void (*demo)(void);                        /* a pretend flight, to try the Gary window */
    bool (*test)(const char *hex);             /* another aircraft as Gary for an hour ("" stops) */
    void (*test_status)(char hex[7], uint32_t *minutes_left);
    void (*test_heard)(char *out, size_t len);  /* what the test has heard, in words */
} webconfig_t;

/* Start the page (call once, when Wi-Fi has an address). */
void webconfig_start(const webconfig_t *cfg);

/* Other pages on the same web server (/health). */
httpd_handle_t webconfig_server(void);            /* NULL until started */
bool webconfig_allow(httpd_req_t *req);           /* home network? if not: 403 sent, false */
