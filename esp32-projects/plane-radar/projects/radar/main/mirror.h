/*
 * ESP32 Plane Radar · mirror.h: the radar for any screen in the house.
 * Ticket 21 (GJA-1028).
 *
 * The screen task publishes the radar's picture as JSON (mirror_json.c)
 * once a second; this module keeps the latest copy and serves it on the
 * settings page's web server, home network only:
 *   /data.json   the data (stage 1)
 *   /mirror      the page that draws it (stage 2: mirror.html)
 *   /health.json how the board itself is doing (version 1.0: vitals.c)
 *   /health      the page that shows it (health.html)
 */
#pragma once
#include <stddef.h>

void mirror_init(void);                               /* once, at boot */
void mirror_publish(const char *json, size_t len);    /* from the screen task */
void mirror_publish_health(const char *json, size_t len);   /* the same, for /health.json */
void mirror_start(void);                              /* after webconfig_start() */
