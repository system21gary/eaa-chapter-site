/*
 * ESP32 Plane Radar · health.h: "never a silent frozen screen".
 * Ticket 20 (GJA-1027).
 *
 * Two watchdogs:
 *  - ESP-IDF's task watchdog (TWDT) watches the screen task and both CPUs.
 *    If one stops for 10 s, the board panics, saves a crash report, and
 *    restarts (sdkconfig.defaults: CONFIG_ESP_TASK_WDT_PANIC).
 *  - Network tasks wait for slow servers, so each one here gets its own
 *    patience instead: it calls health_beat() as it works. Waiting for Wi-Fi
 *    or for work is not being stuck: health_idle() pauses its watch.
 *    health_check(), called every second by a task the TWDT watches,
 *    restarts the board if one stops beating, and says which.
 * Either way, the reason is kept in RTC memory (it survives a restart, not a
 * power cut) and shown on the next start.
 */
#pragma once
#include <stdint.h>

typedef int health_id_t;

/* Watch the calling task: restart if it doesn't beat for 'patience_s'. */
health_id_t health_watch(const char *name, uint32_t patience_s);
void health_beat(health_id_t id);     /* "I'm working, and alive" */
void health_idle(health_id_t id);     /* "waiting, and that's fine" (until the next beat) */

/* Once a second, from a task the TWDT watches (main.c's uptime task). */
void health_check(void);

/* Why the board restarted last time, in words: "" if it was a normal start
 * (power on, flashing, or a restart we asked for). Read once at boot.    */
const char *health_last_restart(void);

/* A restart on purpose (Wi-Fi saved, update installed): not a failure. */
void health_restart(const char *why);
