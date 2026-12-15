/*
 * Mom's Radar · healthweb.h: /health, how the board is doing (from Plane
 * Radar 1.0's mirror.c, without the mirror itself).
 *
 * The screen task publishes the board's vitals (vitals.c) every 10 s; this
 * keeps the latest copy and serves it on the settings page's web server,
 * home network only:
 *   /health.json  the data
 *   /health       the page that shows it (health.html)
 */
#pragma once
#include <stddef.h>

void healthweb_init(void);                            /* once, at boot */
void healthweb_publish(const char *json, size_t len);  /* from the screen task */
void healthweb_start(void);                           /* after webconfig_start() */
