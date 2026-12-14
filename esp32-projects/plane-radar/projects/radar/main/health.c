/*
 * ESP32 Plane Radar · health.c. Ticket 20 (GJA-1027).
 */
#include "health.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "health";

#define WATCH_MAX 8
typedef struct {
    const char *name;
    uint32_t    patience_s;
    int64_t     beat_us;                /* last beat; 0 = idle, not watched */
} watch_t;
static watch_t watches[WATCH_MAX];
static int n_watches;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

/* RTC memory keeps its contents through a restart (not through a power cut).
 * 'magic' tells a real note from the random bits found after power-on.   */
#define NOTE_MAGIC 0x52414452u           /* "RADR" */
typedef struct { uint32_t magic; char text[80]; } note_t;
static RTC_NOINIT_ATTR note_t note;
static char last[80];
static bool read_once;

static void note_set(const char *text)
{
    strlcpy(note.text, text, sizeof(note.text));
    note.magic = NOTE_MAGIC;
}

health_id_t health_watch(const char *name, uint32_t patience_s)
{
    portENTER_CRITICAL(&lock);
    int id = n_watches < WATCH_MAX ? n_watches++ : -1;
    if (id >= 0) watches[id] = (watch_t){ .name = name, .patience_s = patience_s, .beat_us = esp_timer_get_time() };
    portEXIT_CRITICAL(&lock);
    if (id < 0) ESP_LOGE(TAG, "Too many watches: %s not watched", name);
    return id;
}

/* A 64-bit time is two 32-bit stores on this CPU: under the lock, so the
 * check (maybe on the other core) never reads half an old, half a new one. */
static void set_beat(health_id_t id, int64_t t)
{
    if (id < 0) return;
    portENTER_CRITICAL(&lock);
    watches[id].beat_us = t;
    portEXIT_CRITICAL(&lock);
}

void health_beat(health_id_t id) { set_beat(id, esp_timer_get_time()); }
void health_idle(health_id_t id) { set_beat(id, 0); }

void health_check(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < n_watches; i++) {
        portENTER_CRITICAL(&lock);
        int64_t beat = watches[i].beat_us;
        portEXIT_CRITICAL(&lock);
        if (beat == 0) continue;                                 /* idle: fine */
        int64_t quiet_s = (now - beat) / 1000000;
        if (quiet_s > watches[i].patience_s) {
            char why[80];
            snprintf(why, sizeof(why), "the %s task was stuck for %d s", watches[i].name, (int)quiet_s);
            ESP_LOGE(TAG, "Restarting: %s", why);
            note_set(why);
            esp_system_abort(why);                               /* a crash report, then a restart */
        }
    }
}

/* ESP-IDF calls this (if it exists) when the task watchdog fires, just
 * before the panic. It runs in an interrupt: only set the note.          */
void esp_task_wdt_isr_user_handler(void)
{
    note_set("the screen or a CPU stopped for 10 s (task watchdog)");
}

void health_restart(const char *why)
{
    note_set("");                                                /* on purpose: no note */
    ESP_LOGI(TAG, "Restarting: %s", why);
    esp_restart();
}

const char *health_last_restart(void)
{
    if (read_once) return last;
    read_once = true;
    esp_reset_reason_t r = esp_reset_reason();
    bool ours = note.magic == NOTE_MAGIC && r != ESP_RST_POWERON;
    if (ours && note.text[0]) {
        note.text[sizeof(note.text) - 1] = '\0';
        strlcpy(last, note.text, sizeof(last));
    } else if (!ours) {
        switch (r) {                                             /* no note: what the chip says. A crash */
                                                                 /* (panic) has its own report: main.c */
        case ESP_RST_TASK_WDT:
        case ESP_RST_INT_WDT:
        case ESP_RST_WDT:      strlcpy(last, "a watchdog", sizeof(last)); break;
        case ESP_RST_BROWNOUT: strlcpy(last, "the power dipped (brownout)", sizeof(last)); break;
        default:               break;                            /* power on, reset button, flashing */
        }
    }
    note.magic = 0;                                              /* used: the next start is normal */
    if (last[0]) ESP_LOGW(TAG, "Last restart: %s", last);
    return last;
}
