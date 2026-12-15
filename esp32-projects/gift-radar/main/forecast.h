/*
 * Mom's Radar · forecast.h: Solihull's weather in plain words, from Open-Meteo.
 *
 * A background task asks Open-Meteo (https://open-meteo.com) every 30
 * minutes for the weather now and the next few days, using the UK Met
 * Office's model ("ukmo_seamless"), with temperatures in Celsius and wind in
 * miles an hour. One answer is about 1.3 KB.
 *
 * Terms (checked 15 Dec 2026): free for non-commercial use, no key, under
 * 10,000 calls a day (we make about 50), CC BY 4.0: the screen credits
 * "Weather: Open-Meteo, Met Office".
 *
 * The screen task copies the latest with forecast_get() and checks
 * forecast_version() to know when to redraw: the network never touches LVGL.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define FC_DAYS 4                        /* today and the next three */

/* What the little picture shows. */
typedef enum { FC_SUN, FC_MOON, FC_SUN_CLOUD, FC_CLOUD, FC_FOG, FC_DRIZZLE, FC_RAIN,
               FC_SNOW, FC_SLEET, FC_THUNDER } fc_icon_t;

typedef struct {
    int  year, month, mday;              /* the day it's for (UK date)          */
    int  code;                           /* WMO weather code                    */
    int  t_max, t_min;                   /* degrees C, rounded                  */
    int  rain_pct;                       /* chance of rain, %; -1 unknown       */
    int  wind_mph;                       /* strongest wind, mph; -1 unknown     */
} fc_day_t;

typedef struct {
    bool     have;                       /* a good answer to show               */
    time_t   fetched;                    /* when (UTC); 0 if the clock wasn't set */
    int64_t  fetched_us;                 /* esp_timer time of the last good answer */
    int      temp, feels;                /* now: degrees C, rounded             */
    int      code;                       /* now: WMO weather code               */
    int      wind_mph, gust_mph;         /* now; -1 unknown                     */
    bool     is_day;
    fc_day_t day[FC_DAYS];
    int      n_days;
} forecast_t;

/* Pure C (forecast_parse.c, tested on a PC): read Open-Meteo's JSON.
 * Returns false if it isn't a usable answer. */
bool forecast_parse(const char *json, size_t len, forecast_t *out);

/* Plain words for a WMO code: "Sunny", "Light rain", "Fog"...  */
const char *fc_words(int code, bool is_day);
fc_icon_t fc_icon(int code, bool is_day);
/* "Calm", "Light winds", "Breezy", "Windy", "Very windy", "Gales" */
const char *fc_wind_words(int mph, int gust_mph);
/* "Dry", "Might rain", "Rain likely"... from the chance of rain. "" unknown. */
const char *fc_rain_words(int pct);

#ifdef ESP_PLATFORM                      /* the task (forecast.c); not in the PC tests */
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
void forecast_start(EventGroupHandle_t net, EventBits_t online_bit);
void forecast_get(forecast_t *out);
uint32_t forecast_version(void);
typedef struct { uint32_t asked, failed; int last_status; } forecast_stats_t;
void forecast_stats(forecast_stats_t *out);
#endif
